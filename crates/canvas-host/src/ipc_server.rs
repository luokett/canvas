use canvas_core::ipc::{decode_command, encode_line, HostCommand, HostEvent, HostStatus};
use std::io;
use std::sync::mpsc::Sender;
use std::sync::{Arc, Mutex};

fn encoded<T: serde::Serialize>(value: &T) -> io::Result<Vec<u8>> {
    let mut line = encode_line(value)
        .map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error.to_string()))?;
    if !line.ends_with('\n') {
        line.push('\n');
    }
    Ok(line.into_bytes())
}

fn status_event(status: &Arc<Mutex<HostStatus>>) -> HostEvent {
    match status.lock() {
        Ok(status) => HostEvent::Status {
            status: status.clone(),
        },
        Err(_) => HostEvent::Error {
            message: "status lock poisoned".to_string(),
        },
    }
}

#[cfg(windows)]
mod imp {
    use super::*;
    use std::ffi::c_void;
    use std::io::{Read, Write};
    use windows::core::w;
    use windows::Win32::Foundation::{CloseHandle, HANDLE};
    use windows::Win32::Storage::FileSystem::{
        FlushFileBuffers, ReadFile, WriteFile, PIPE_ACCESS_DUPLEX,
    };
    use windows::Win32::System::Pipes::{
        ConnectNamedPipe, CreateNamedPipeW, DisconnectNamedPipe, PIPE_READMODE_BYTE,
        PIPE_TYPE_BYTE, PIPE_WAIT,
    };

    const PIPE_PATH: &str = r"\\.\pipe\canvas-host";

    pub fn serve(command_tx: Sender<HostCommand>, status: Arc<Mutex<HostStatus>>) {
        std::thread::spawn(move || {
            // 使用 Win32 阻塞命名管道：std::fs 打开管道路径不能完成可靠的服务端 accept。
            loop {
                let pipe = unsafe {
                    CreateNamedPipeW(
                        w!(r"\\.\pipe\canvas-host"),
                        PIPE_ACCESS_DUPLEX,
                        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                        8,
                        64 * 1024,
                        64 * 1024,
                        0,
                        None,
                    )
                };
                if pipe.is_invalid() {
                    std::thread::sleep(std::time::Duration::from_millis(200));
                    continue;
                }

                let connected = unsafe { ConnectNamedPipe(pipe, None) }.is_ok();
                if !connected {
                    unsafe {
                        let _ = CloseHandle(pipe);
                    }
                    continue;
                }

                let mut data = Vec::new();
                let mut buffer = [0u8; 4096];
                loop {
                    let mut read = 0u32;
                    let ok = unsafe {
                        ReadFile(pipe, Some(&mut buffer), Some(&mut read), None)
                    }
                    .is_ok();
                    if !ok || read == 0 {
                        break;
                    }
                    data.extend_from_slice(&buffer[..read as usize]);
                    if data.contains(&b'\n') {
                        break;
                    }
                }

                let response = match std::str::from_utf8(&data)
                    .ok()
                    .and_then(|text| text.lines().next())
                {
                    Some(line) => match decode_command(line) {
                        Ok(command) => {
                            let response = if matches!(command, HostCommand::GetStatus) {
                                Some(status_event(&status))
                            } else {
                                None
                            };
                            let _ = command_tx.send(command);
                            response
                        }
                        Err(error) => Some(HostEvent::Error {
                            message: error.to_string(),
                        }),
                    },
                    None => Some(HostEvent::Error {
                        message: "empty IPC request".to_string(),
                    }),
                };

                if let Some(response) = response {
                    if let Ok(bytes) = encoded(&response) {
                        let mut written = 0u32;
                        unsafe {
                            let _ = WriteFile(pipe, Some(&bytes), Some(&mut written), None);
                            let _ = FlushFileBuffers(pipe);
                        }
                    }
                }
                unsafe {
                    let _ = DisconnectNamedPipe(pipe);
                    let _ = CloseHandle(pipe);
                }
            }
        });
    }

    /// 仅用于宿主单实例转发和 --status 自测；正式协议定义及编解码在 canvas-core。
    pub fn send_command(command: &HostCommand) -> io::Result<Option<HostEvent>> {
        let wants_status = matches!(command, HostCommand::GetStatus);
        let mut file = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(PIPE_PATH)?;
        file.write_all(&encoded(command)?)?;
        file.flush()?;
        if !wants_status {
            return Ok(None);
        }
        let mut response = String::new();
        file.read_to_string(&mut response)?;
        let line = response
            .lines()
            .next()
            .ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "empty status response"))?;
        let value: HostEvent = serde_json::from_str(line)
            .map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?;
        Ok(Some(value))
    }
}

#[cfg(windows)]
pub use imp::{send_command, serve};

#[cfg(all(not(windows), unix))]
mod imp {
    use super::*;
    use std::io::{BufRead, BufReader, Write};
    use std::os::unix::net::{UnixListener, UnixStream};

    const SOCKET_PATH: &str = "/tmp/canvas-host.sock";

    pub fn serve(command_tx: Sender<HostCommand>, status: Arc<Mutex<HostStatus>>) {
        std::thread::spawn(move || {
            let _ = std::fs::remove_file(SOCKET_PATH);
            let listener = match UnixListener::bind(SOCKET_PATH) {
                Ok(listener) => listener,
                Err(_) => return,
            };
            for stream in listener.incoming().flatten() {
                handle_stream(stream, &command_tx, &status);
            }
        });
    }

    fn handle_stream(
        stream: UnixStream,
        command_tx: &Sender<HostCommand>,
        status: &Arc<Mutex<HostStatus>>,
    ) {
        let mut reader = BufReader::new(stream);
        let mut line = String::new();
        if reader.read_line(&mut line).unwrap_or(0) == 0 {
            return;
        }
        let mut stream = reader.into_inner();
        match decode_command(line.trim()) {
            Ok(HostCommand::GetStatus) => {
                if let Ok(bytes) = encoded(&status_event(status)) {
                    let _ = stream.write_all(&bytes);
                }
            }
            Ok(cmd) => {
                let _ = command_tx.send(cmd);
            }
            Err(e) => {
                let ev = HostEvent::Error {
                    message: e.to_string(),
                };
                if let Ok(bytes) = encoded(&ev) {
                    let _ = stream.write_all(&bytes);
                }
            }
        }
    }

    pub fn send_command(cmd: &HostCommand) -> io::Result<Option<HostEvent>> {
        let mut stream = UnixStream::connect(SOCKET_PATH)?;
        stream.write_all(&encoded(cmd)?)?;
        if matches!(cmd, HostCommand::GetStatus) {
            let mut reader = BufReader::new(stream);
            let mut line = String::new();
            reader.read_line(&mut line)?;
            let ev: HostEvent = serde_json::from_str(line.trim())
                .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
            Ok(Some(ev))
        } else {
            Ok(None)
        }
    }
}

#[cfg(all(not(windows), unix))]
pub use imp::{send_command, serve};

#[cfg(not(any(windows, unix)))]
pub fn serve(_command_tx: Sender<HostCommand>, _status: Arc<Mutex<HostStatus>>) {}

#[cfg(not(any(windows, unix)))]
pub fn send_command(_cmd: &HostCommand) -> io::Result<Option<HostEvent>> {
    Err(io::Error::new(io::ErrorKind::Unsupported, "ipc unsupported"))
}

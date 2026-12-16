use canvas_core::WallpaperItem;
use std::path::Path;

pub struct Player {
    #[cfg(windows)]
    mpv: Option<libmpv2::Mpv>,
    hwnd: Option<isize>,
    fps_cap: u32,
    muted: bool,
}

impl Player {
    pub fn new(hwnd: Option<isize>) -> Self {
        Self {
            #[cfg(windows)]
            mpv: None,
            hwnd,
            fps_cap: 30,
            muted: false,
        }
    }

    pub fn set_hwnd(&mut self, hwnd: Option<isize>) {
        self.hwnd = hwnd;
    }

    #[cfg(windows)]
    pub fn play(&mut self, path: &Path, item: &WallpaperItem) -> std::io::Result<()> {
        let hwnd = self.hwnd.ok_or_else(|| {
            std::io::Error::new(std::io::ErrorKind::InvalidInput, "缺少 mpv 渲染窗口")
        })?;
        let fps_cap = self.fps_cap.max(1);
        let muted = self.muted || item.web_audio_muted;
        let volume = (item.web_audio_volume * 100.0).clamp(0.0, 100.0);

        let mpv = libmpv2::Mpv::with_initializer(|init| {
            init.set_property("wid", hwnd as i64)?;
            // 硬解优先，驱动不支持时 auto-safe 自动回退，避免壁纸进程卡死。
            init.set_property("hwdec", "auto-safe")?;
            init.set_property("vo", "gpu")?;
            init.set_property("loop-file", "inf")?;
            init.set_property("video-sync", "display-resample")?;
            init.set_property("framedrop", "vo")?;
            init.set_property("mute", muted)?;
            init.set_property("volume", volume)?;
            init.set_property("speed", item.playback_rate.max(0.01))?;
            init.set_property("panscan", 0.0f64)?;
            // scale 采用 2^zoom 映射；offset 按 mpv 归一化画面坐标映射为 video-pan。
            init.set_property("video-zoom", item.scale.max(0.01).log2())?;
            init.set_property("video-pan-x", item.offset_x)?;
            init.set_property("video-pan-y", item.offset_y)?;
            // 图片也交给 mpv，统一硬解、暂停和销毁路径，不维护第二套 GDI/D3D 渲染器。
            init.set_property("image-display-duration", "inf")?;
            // vf=fps 在进入渲染前限帧，比仅覆盖 display-fps 更省电。
            init.set_property("vf", format!("fps={fps_cap}"))?;
            Ok(())
        })
        .map_err(|error| std::io::Error::new(std::io::ErrorKind::Other, error.to_string()))?;

        let path = path.to_string_lossy();
        mpv.command("loadfile", &[path.as_ref(), "replace"])
            .map_err(|error| std::io::Error::new(std::io::ErrorKind::Other, error.to_string()))?;
        self.mpv = Some(mpv);
        Ok(())
    }

    #[cfg(not(windows))]
    pub fn play(&mut self, _path: &Path, _item: &WallpaperItem) -> std::io::Result<()> {
        Err(std::io::Error::new(
            std::io::ErrorKind::Unsupported,
            "mpv wallpaper player is Windows only",
        ))
    }

    #[cfg(windows)]
    pub fn pause(&mut self) -> std::io::Result<()> {
        if let Some(mpv) = &self.mpv {
            // pause 会停止 mpv 解码/渲染推进；不销毁窗口，恢复无需重新挂载桌面。
            set_property(mpv, "pause", true)?;
        }
        Ok(())
    }

    #[cfg(not(windows))]
    pub fn pause(&mut self) -> std::io::Result<()> {
        Ok(())
    }

    #[cfg(windows)]
    pub fn resume(&mut self) -> std::io::Result<()> {
        if let Some(mpv) = &self.mpv {
            set_property(mpv, "pause", false)?;
        }
        Ok(())
    }

    #[cfg(not(windows))]
    pub fn resume(&mut self) -> std::io::Result<()> {
        Ok(())
    }

    #[cfg(windows)]
    pub fn stop(&mut self) -> std::io::Result<()> {
        if let Some(mpv) = self.mpv.take() {
            let _ = mpv.command("stop", &[]);
        }
        Ok(())
    }

    #[cfg(not(windows))]
    pub fn stop(&mut self) -> std::io::Result<()> {
        Ok(())
    }

    pub fn set_muted(&mut self, muted: bool) -> std::io::Result<()> {
        self.muted = muted;
        #[cfg(windows)]
        if let Some(mpv) = &self.mpv {
            set_property(mpv, "mute", muted)?;
        }
        Ok(())
    }

    pub fn set_fps_cap(&mut self, fps: u32) -> std::io::Result<()> {
        self.fps_cap = fps.clamp(1, 240);
        #[cfg(windows)]
        if let Some(mpv) = &self.mpv {
            set_property(mpv, "vf", format!("fps={}", self.fps_cap))?;
        }
        Ok(())
    }
}

#[cfg(windows)]
fn set_property<T: libmpv2::SetData>(
    mpv: &libmpv2::Mpv,
    name: &str,
    value: T,
) -> std::io::Result<()> {
    mpv.set_property(name, value)
        .map_err(|error| std::io::Error::new(std::io::ErrorKind::Other, error.to_string()))
}

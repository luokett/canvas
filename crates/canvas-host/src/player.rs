//! 视频/图片壁纸播放：libmpv 硬解直出到桌面挂载窗口。
//!
//! 多屏：每个表面一份 mpv 实例（跨屏模式只有一个表面，即单份解码）；
//! 仅主表面出声，副屏静音避免回声。开销：hwdec=auto-safe 硬解优先、
//! vf=fps 限帧、图片静态暂停（零重绘）、pause 停解码/渲染推进。

use canvas_core::{WallpaperItem, WallpaperKind};
use std::path::Path;

pub struct Player {
    #[cfg(windows)]
    instances: Vec<libmpv2::Mpv>,
    fps_cap: u32,
    muted: bool,
    volume: f64,
    /// instances 中主表面的下标（唯一出声的实例）。
    primary_index: usize,
}

impl Player {
    pub fn new(fps_cap: u32, muted: bool, volume: f64) -> Self {
        Self {
            #[cfg(windows)]
            instances: Vec::new(),
            fps_cap: fps_cap.clamp(1, 240),
            muted,
            volume: volume.clamp(0.0, 1.0),
            primary_index: 0,
        }
    }

    pub fn is_active(&self) -> bool {
        #[cfg(windows)]
        {
            !self.instances.is_empty()
        }
        #[cfg(not(windows))]
        {
            false
        }
    }

    /// 在给定表面窗口上播放（surfaces 为 (hwnd, 是否主屏)）。
    /// 旧实例先全部销毁再建新的，避免切壁纸时解码器叠加驻留。
    #[cfg(windows)]
    pub fn play(
        &mut self,
        path: &Path,
        item: &WallpaperItem,
        surfaces: &[(isize, bool)],
    ) -> std::io::Result<()> {
        self.stop()?;
        if surfaces.is_empty() {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "缺少 mpv 渲染窗口",
            ));
        }
        let mut first_error = None;
        for (hwnd, primary) in surfaces {
            match self.create_instance(path, item, *hwnd, *primary) {
                Ok(mpv) => {
                    if *primary {
                        self.primary_index = self.instances.len();
                    }
                    self.instances.push(mpv);
                }
                Err(error) => {
                    if first_error.is_none() {
                        first_error = Some(error);
                    }
                }
            }
        }
        if self.instances.is_empty() {
            return Err(first_error.unwrap_or_else(|| {
                std::io::Error::new(std::io::ErrorKind::Other, "mpv 实例创建失败")
            }));
        }
        Ok(())
    }

    #[cfg(windows)]
    fn create_instance(
        &self,
        path: &Path,
        item: &WallpaperItem,
        hwnd: isize,
        primary: bool,
    ) -> std::io::Result<libmpv2::Mpv> {
        let is_image =
            item.kind == WallpaperKind::Image || item.kind == WallpaperKind::ProjectPreview;
        // 图片静态：限到 1fps 且初始暂停，首帧呈现后零重绘/零解码。
        let fps_cap = if is_image { 1 } else { self.fps_cap.max(1) };
        // 仅主表面出声；副屏与全局/条目静音都强制 mute。
        let muted = self.muted || item.web_audio_muted || !primary;
        let volume = if item.web_audio_volume >= 0.0 {
            item.web_audio_volume * 100.0
        } else {
            self.volume * 100.0
        }
        .clamp(0.0, 100.0);

        let mpv = libmpv2::Mpv::with_initializer(|init| {
            // 不读用户 mpv.conf，免其 vo/wid 配置干扰壁纸播放。
            init.set_property("config", "no")?;
            init.set_property("osc", "no")?;
            init.set_property("input-default-bindings", "no")?;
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
            // scale 采用 2^zoom 映射；offset 按 mpv 归一化坐标映射为 video-pan。
            init.set_property("video-zoom", item.scale.max(0.01).log2())?;
            init.set_property("video-pan-x", item.offset_x)?;
            init.set_property("video-pan-y", item.offset_y)?;
            init.set_property("image-display-duration", "inf")?;
            // vf=fps 在进入渲染前限帧，比仅覆盖 display-fps 更省电。
            init.set_property("vf", format!("fps={fps_cap}"))?;
            if is_image {
                init.set_property("pause", true)?;
            }
            Ok(())
        })
        .map_err(|error| std::io::Error::new(std::io::ErrorKind::Other, error.to_string()))?;

        let path = path.to_string_lossy();
        mpv.command("loadfile", &[path.as_ref(), "replace"])
            .map_err(|error| std::io::Error::new(std::io::ErrorKind::Other, error.to_string()))?;
        Ok(mpv)
    }

    #[cfg(not(windows))]
    pub fn play(
        &mut self,
        _path: &Path,
        _item: &WallpaperItem,
        _surfaces: &[(isize, bool)],
    ) -> std::io::Result<()> {
        Err(std::io::Error::new(
            std::io::ErrorKind::Unsupported,
            "mpv wallpaper player is Windows only",
        ))
    }

    pub fn pause(&mut self) -> std::io::Result<()> {
        #[cfg(windows)]
        for mpv in &self.instances {
            // pause 停止解码/渲染推进；不销毁窗口，恢复无需重新挂载。
            set_property(mpv, "pause", true)?;
        }
        Ok(())
    }

    pub fn resume(&mut self) -> std::io::Result<()> {
        #[cfg(windows)]
        for mpv in &self.instances {
            set_property(mpv, "pause", false)?;
        }
        Ok(())
    }

    pub fn stop(&mut self) -> std::io::Result<()> {
        #[cfg(windows)]
        {
            // take 后逐个 stop+drop，解码器/GPU 资源立即释放，不驻留。
            for mpv in self.instances.drain(..) {
                let _ = mpv.command("stop", &[]);
            }
        }
        Ok(())
    }

    pub fn set_muted(&mut self, muted: bool) -> std::io::Result<()> {
        self.muted = muted;
        #[cfg(windows)]
        for (index, mpv) in self.instances.iter().enumerate() {
            // 仅主表面出声，副屏恒静音防回声。
            set_property(mpv, "mute", muted || index != self.primary_index)?;
        }
        Ok(())
    }

    pub fn set_fps_cap(&mut self, fps: u32) -> std::io::Result<()> {
        self.fps_cap = fps.clamp(1, 240);
        #[cfg(windows)]
        for mpv in &self.instances {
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

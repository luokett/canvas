#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

// 入口只做转发：业务逻辑、命令注册、状态管理都在 lib.rs，
// 这样同一份代码既能被单元测试引用，也能作为 Tauri 二进制运行。
fn main() {
    canvas_app_lib::run()
}

fn main() {
    // frontendDist 资产在 generate_context! 展开期读入，tauri-build 不对
    // 它发 rerun-if-changed；不加这行，CI rust-cache 命中时会嵌旧前端。
    println!("cargo:rerun-if-changed=../src");
    tauri_build::build();
}

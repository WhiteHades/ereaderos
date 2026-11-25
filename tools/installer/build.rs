//! Windows: the icon becomes the executable's own resource 1, which Explorer shows and each
//! window loads at the size it draws, so nothing is decoded at launch. Other systems need nothing.

fn main() {
    println!("cargo:rerun-if-changed=assets/ereaderos.ico");
    println!("cargo:rerun-if-changed=assets/ereaderos.rc");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") { return }
    let out = std::path::Path::new(&std::env::var("OUT_DIR").unwrap()).join("icon.o");
    let windres = std::env::var("WINDRES").unwrap_or_else(|_| "x86_64-w64-mingw32-windres".into());
    let built = std::process::Command::new(&windres).args(["-O", "coff", "assets/ereaderos.rc", "-o"]).arg(&out).status();
    assert!(built.is_ok_and(|s| s.success()), "{windres} could not build the icon resource");
    println!("cargo:rustc-link-arg-bins={}", out.display());
}

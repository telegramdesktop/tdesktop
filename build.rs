use std::{env, path::PathBuf};

fn main() {
    // Support the unprivileged, pinned TDLib installation in TELEFORGE.md.
    // System-wide installs require no additional linker options.
    println!("cargo:rerun-if-env-changed=TDLIB_LIB_DIR");
    println!("cargo:rerun-if-env-changed=HOME");
    let path = env::var_os("TDLIB_LIB_DIR").map(PathBuf::from).or_else(|| {
        env::var_os("HOME").map(|home| PathBuf::from(home).join(".local/opt/teleforge-tdlib/lib"))
    });
    if let Some(dir) = path {
        let lib = dir.join("libtdjson.so");
        println!("cargo:rerun-if-changed={}", lib.display());
        if dir.is_absolute() && lib.is_file() {
            println!("cargo:rustc-link-search=native={}", dir.display());
            println!("cargo:rustc-link-arg=-Wl,-rpath,{}", dir.display());
        }
    }
}

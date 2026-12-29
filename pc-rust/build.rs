fn main() {
    println!("cargo:rerun-if-changed=assets/s24webcam.ico");
    println!("cargo:rerun-if-changed=assets/icon_64.rgba");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        let mut res = winresource::WindowsResource::new();
        res.set_icon("assets/s24webcam.ico");
        res.set("ProductName", "S24 Webcam");
        res.set("FileDescription", "S24 Webcam — Samsung Galaxy S24 por USB");
        if let Err(e) = res.compile() {
            panic!("No se pudo compilar el recurso de ícono Windows: {e}");
        }
    }
}

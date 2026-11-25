//! ereaderOS installer: puts ereaderOS on a Kindle Paperwhite 4 from Windows, macOS or Linux.
//! It finds the Kindle, checks it, copies the ereaderOS folder and verifies every byte, then
//! waits until ereaderOS answers on the USB cable. The install itself runs on the Kindle, from
//! KUAL, as the guide describes.

#![forbid(unsafe_code)]
// A window, not a console window, on Windows.
#![cfg_attr(windows, windows_subsystem = "windows")]

use rune::{AppSpec, Color, Cx, El, Icon, TextStyle, Tx, Waker, col, el, icon, row, text};
use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, TcpStream};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

const ZIP: &str = "ereaderos-kindle-paperwhite-4.zip";
const DOWNLOAD: &str = "https://github.com/WhiteHades/ereaderos/releases/latest/download/ereaderos-kindle-paperwhite-4.zip";
const GUIDE: &str = "https://ereaderos.org/start/install/";
const JAILBREAK: &str = "https://kindlemodding.org/jailbreak-wizard.html";
const NEED_MB: u64 = 300;

// The ereaderOS mark, as in assets/ereaderos-logo.svg: an e whose crossbar runs on like a line of text.
static LOGO: Icon = Icon {
    name: "ereaderos",
    view: 35.1,
    body: r#"<g transform="translate(-8.8 -6.95)"><path d="M11.8 24.5H41M36.2 24.5c0-7-5.4-12.5-12.2-12.5S11.8 17.5 11.8 24.5 17.3 37 24.3 37c4.3 0 7.6-1.6 10-4.6" fill="none" stroke="currentColor" stroke-width="5.4" stroke-linecap="round" stroke-linejoin="round"/></g>"#,
};

// The ereaderOS palette: white page, black ink, the panel's grays.
const PAGE: Color = gray(1.0);
const INK: Color = gray(0.0);
const SOFT: Color = gray(0.33);
const LINE: Color = gray(0.87);
const fn gray(v: f32) -> Color { Color { r: v, g: v, b: v, a: 1.0 } }
// The ereaderOS type scale: a large regular title, body text, and body text in bold.
const TITLE: TextStyle = TextStyle::new(30.0, 400.0);
const BODY: TextStyle = TextStyle::new(15.0, 400.0);
const STRONG: TextStyle = TextStyle::new(15.0, 700.0);

#[derive(Clone, PartialEq)]
enum Kindle {
    Missing,
    /// A Kindle drive: its folder, free megabytes, and whether KUAL is on it.
    Drive { root: PathBuf, free_mb: u64, kual: bool },
    /// A Kindle already running ereaderOS, by the name it gives on LocalSend.
    Running(String),
}

#[derive(Clone, PartialEq)]
enum Work { Idle, Busy(String), Copied, Ejected, Failed(String) }

enum Msg { Found(Kindle), Work(Work) }

struct State { kindle: Kindle, work: Work, inbox: Arc<Mutex<Vec<Msg>>>, waker: Option<Waker> }

impl State {
    fn post(inbox: &Arc<Mutex<Vec<Msg>>>, waker: &Option<Waker>, msg: Msg) {
        inbox.lock().unwrap().push(msg);
        if let Some(wake) = waker { wake(); }
    }
}

// ---- finding the Kindle ----------------------------------------------------

/// A drive with the Kindle's own folders, or a USB link with ereaderOS behind it.
fn find() -> Kindle {
    if let Some(name) = running() { return Kindle::Running(name); }
    let Ok(disks) = sysinfo::Disks::new_with_refreshed_list() else { return Kindle::Missing };
    for disk in disks.iter() {
        let root = disk.mount_point();
        if root.join("documents").is_dir() && root.join("system").is_dir() {
            let kual = root.join("documents/KUAL.kual").exists() || root.join("extensions").is_dir();
            return Kindle::Drive { root: root.to_path_buf(), free_mb: disk.available_space() >> 20, kual };
        }
    }
    Kindle::Missing
}

/// ereaderOS gives the computer on its cable an address 10.47.N.1 and answers LocalSend at N.2.
fn running() -> Option<String> {
    for iface in if_addrs::get_if_addrs().ok()? {
        let IpAddr::V4(ip) = iface.ip() else { continue };
        let [a, b, n, 1] = ip.octets() else { continue };
        if (a, b) != (10, 47) { continue; }
        let peer = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 47, n, 2)), 53317);
        let mut s = TcpStream::connect_timeout(&peer, Duration::from_millis(800)).ok()?;
        s.set_read_timeout(Some(Duration::from_millis(800))).ok()?;
        s.write_all(b"GET /api/localsend/v2/info HTTP/1.0\r\n\r\n").ok()?;
        let mut body = String::new();
        let _ = s.read_to_string(&mut body);
        let alias = body.split("\"alias\":\"").nth(1)?.split('"').next()?;
        return Some(alias.to_owned());
    }
    None
}

// ---- copying ---------------------------------------------------------------

fn sha256(bytes: &[u8]) -> String {
    Sha256::digest(bytes).iter().map(|b| format!("{b:02x}")).collect()
}

/// The release ZIP: next to this app or in Downloads, else downloaded, then checked.
fn package(say: &dyn Fn(&str)) -> Result<Vec<u8>, String> {
    let mut places = vec![std::env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf))];
    places.push(std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(|h| PathBuf::from(h).join("Downloads")));
    for dir in places.into_iter().flatten() {
        if let Ok(bytes) = std::fs::read(dir.join(ZIP)) {
            say("Checking the download");
            if let Ok(sum) = std::fs::read_to_string(dir.join(format!("{ZIP}.sha256"))) {
                if !sum.starts_with(&sha256(&bytes)) { return Err("The download is damaged. Download it again.".into()); }
            }
            return Ok(bytes);
        }
    }
    say("Downloading ereaderOS");
    // curl ships with Windows 10 and later, macOS and Linux, so the app carries no TLS stack.
    let get = |url: &str| -> Result<Vec<u8>, String> {
        let out = run("curl").args(["-fsSL", "--proto", "=https", "--tlsv1.2", "--max-filesize", "268435456", url]).output()
            .map_err(|_| "No connection to GitHub. Check the internet, then try again.")?;
        match out.status.code() {
            Some(0) => Ok(out.stdout),
            // 22: GitHub answered, but has no such file.
            Some(22) => Err("GitHub has no ereaderOS release yet. Try again later.".into()),
            _ => Err("No connection to GitHub. Check the internet, then try again.".into()),
        }
    };
    let bytes = get(DOWNLOAD)?;
    say("Checking the download");
    let sum = String::from_utf8(get(&format!("{DOWNLOAD}.sha256"))?).unwrap_or_default();
    if !sum.starts_with(&sha256(&bytes)) { return Err("The download is damaged. Try again.".into()); }
    Ok(bytes)
}

/// Unpacks the extension beside the old one, verifies every file against its list,
/// syncs it, then swaps it in: a pulled cable never leaves half a folder.
fn copy(root: &Path, say: &dyn Fn(&str)) -> Result<(), String> {
    if !root.join("documents").is_dir() || !root.join("system").is_dir() { return Err("This is not a Kindle drive.".into()); }
    let bytes = package(say)?;
    say("Copying to the Kindle");
    let mut zip = zip::ZipArchive::new(std::io::Cursor::new(bytes)).map_err(|_| "The download is damaged. Try again.")?;
    let ext = root.join("extensions");
    let new = ext.join(".ereaderos-new");
    let _ = std::fs::remove_dir_all(&new);
    let full = |e: std::io::Error| if e.kind() == std::io::ErrorKind::StorageFull { format!("Free {NEED_MB} MB on the Kindle first.") } else { format!("Copying failed: {e}") };
    for i in 0..zip.len() {
        let mut entry = zip.by_index(i).map_err(|_| "The download is damaged. Try again.")?;
        let Some(name) = entry.enclosed_name() else { continue };
        let Ok(rel) = name.strip_prefix("extensions/ereaderos") else { continue };
        let path = new.join(rel);
        if entry.is_dir() { std::fs::create_dir_all(&path).map_err(full)?; continue; }
        if let Some(dir) = path.parent() { std::fs::create_dir_all(dir).map_err(full)?; }
        let mut out = std::fs::File::create(&path).map_err(full)?;
        std::io::copy(&mut entry, &mut out).map_err(full)?;
        out.sync_all().map_err(full)?;
    }
    say("Checking the copy");
    let sums = std::fs::read_to_string(new.join("payload/SHA256SUMS")).map_err(|_| "The copy is incomplete. Try again.")?;
    for line in sums.lines() {
        let (sum, file) = line.split_once("  ").ok_or("The copy is incomplete. Try again.")?;
        let read = std::fs::read(new.join("payload").join(file)).map_err(|_| "The copy is incomplete. Try again.")?;
        if sha256(&read) != sum { return Err("The copy on the Kindle is damaged. Try again.".into()); }
    }
    let old = ext.join("ereaderos");
    let _ = std::fs::remove_dir_all(&old);
    std::fs::rename(&new, &old).map_err(full)?;
    Ok(())
}

/// A helper program, without the console window Windows would flash for it.
fn run(program: &str) -> std::process::Command {
    let mut command = std::process::Command::new(program);
    #[cfg(windows)]
    std::os::windows::process::CommandExt::creation_flags(&mut command, 0x0800_0000); // CREATE_NO_WINDOW
    command
}

/// Lets the computer finish writing, then releases the drive.
fn eject(root: &Path) -> bool {
    let r = root.to_string_lossy();
    let status = if cfg!(windows) {
        let letter = r.trim_end_matches('\\');
        run("powershell").args(["-NoProfile", "-Command",
            &format!("(New-Object -comObject Shell.Application).Namespace(17).ParseName('{letter}').InvokeVerb('Eject')")]).status()
    } else if cfg!(target_os = "macos") {
        run("diskutil").args(["eject", &r]).status()
    } else {
        run("udisksctl").args(["unmount", "--no-user-interaction", "-p", &device(root).unwrap_or_default()]).status()
            .or_else(|_| run("umount").arg(&*r).status())
    };
    status.is_ok_and(|s| s.success())
}

/// The block device under a mount point, for udisksctl, from /proc/self/mounts.
fn device(root: &Path) -> Option<String> {
    let mounts = std::fs::read_to_string("/proc/self/mounts").ok()?;
    let line = mounts.lines().find(|l| l.split(' ').nth(1) == Some(&*root.to_string_lossy()))?;
    Some(line.split(' ').next()?.trim_start_matches("/dev/").to_owned())
}

fn open(url: &str) {
    let _ = if cfg!(windows) { run("cmd").args(["/C", "start", "", url]).spawn() }
        else if cfg!(target_os = "macos") { run("open").arg(url).spawn() }
        else { run("xdg-open").arg(url).spawn() };
}

// ---- the window ------------------------------------------------------------

/// One step: a filled dot when done, a ring when not yet, and a line under it.
fn step(n: &str, title: &str, note: &str, done: bool) -> El {
    let dot = el().size(14.0, 14.0).radius(7.0).border(2.0, INK).fill(if done { INK } else { PAGE });
    row().w_full().gap(16.0).py(14.0).border_sides([0.0, 0.0, 1.0, 0.0], LINE)
        .child(col().pt(5.0).child(dot))
        .child(col().grow(1.0).shrink().gap(4.0)
            .child(text(format!("{n}  {title}")).font(STRONG).color(INK))
            .child(text(note.to_owned()).font(BODY).color(SOFT).w_full()))
}

fn button(key: &str, label: &str, primary: bool, press: fn(&mut State)) -> El {
    el().key(key).role("button").label(label.to_owned()).focusable(true).h(48.0).px(20.0).center().radius(12.0)
        .fill(if primary { INK } else { PAGE }).border(1.0, INK)
        .child(text(label.to_owned()).font(STRONG).color(if primary { PAGE } else { INK }))
        .on_press(press)
}

fn view(s: &State, _: &mut Cx<State>) -> El {
    let (found, checked) = match &s.kindle {
        Kindle::Missing => ("Connect the Kindle with a USB cable that carries data.".to_owned(), None),
        Kindle::Drive { kual, free_mb, .. } => ("Kindle found.".to_owned(), Some(if !kual {
            "This Kindle is not jailbroken yet. Follow the jailbreak guide, then connect it again.".to_owned()
        } else if *free_mb < NEED_MB {
            format!("Free {} MB on the Kindle, then connect it again.", NEED_MB - free_mb)
        } else { "Jailbroken, with room for ereaderOS.".to_owned() })),
        Kindle::Running(name) => (format!("{name} runs ereaderOS."), Some("Nothing to check.".to_owned())),
    };
    let ready = matches!(&s.kindle, Kindle::Drive { kual: true, free_mb, .. } if *free_mb >= NEED_MB);
    let running = matches!(s.kindle, Kindle::Running(_));
    let copied = matches!(s.work, Work::Copied | Work::Ejected) || running;
    let copy_note = match &s.work {
        Work::Idle if running => "Nothing to copy.".to_owned(),
        Work::Idle => "The installer copies one folder to the Kindle and checks every file.".to_owned(),
        Work::Busy(what) => format!("{what}…"),
        Work::Copied | Work::Ejected => "Copied and checked.".to_owned(),
        Work::Failed(why) => why.clone(),
    };
    let finish = if running { "Done. Send books with LocalSend.".to_owned() }
        else if s.work == Work::Ejected { "Unplug the Kindle. Open KUAL, choose ereaderOS, then Install ereaderOS. This window says when it runs.".to_owned() }
        else { "On the Kindle: KUAL, then ereaderOS, then Install ereaderOS.".to_owned() };

    let action = if running { button("done", "Close", true, |_| std::process::exit(0)) }
        else if s.work == Work::Copied { button("eject", "Eject the Kindle", true, eject_now) }
        else if matches!(s.work, Work::Busy(_)) || s.work == Work::Ejected { el() }
        else if ready { button("copy", "Copy ereaderOS", true, copy_now) }
        else if matches!(s.kindle, Kindle::Drive { kual: false, .. }) { button("jailbreak", "Open the jailbreak guide", true, |_| open(JAILBREAK)) }
        else { el() };

    col().w_full().h_full().padding(32.0).gap(8.0).fill(PAGE)
        .child(row().gap(10.0).items_center().child(icon(&LOGO, 30.0).color(INK)).child(text("ereaderOS").font(TITLE).color(INK)))
        .child(text("for Kindle Paperwhite 4").font(BODY).color(SOFT))
        .child(col().w_full().pt(16.0)
            .child(step("1", "Connect", &found, s.kindle != Kindle::Missing))
            .child(step("2", "Check", checked.as_deref().unwrap_or("Waiting for the Kindle."), ready || running || copied))
            .child(step("3", "Copy", &copy_note, copied))
            .child(step("4", "Install on the Kindle", &finish, running)))
        .child(el().grow(1.0))
        .child(row().w_full().gap(12.0).child(action).child(el().grow(1.0))
            .child(button("help", "Help", false, |_| open(GUIDE))))
}

fn copy_now(s: &mut State) {
    let Kindle::Drive { root, .. } = s.kindle.clone() else { return };
    s.work = Work::Busy("Starting".into());
    let (inbox, waker) = (s.inbox.clone(), s.waker.clone());
    std::thread::spawn(move || {
        let say = |what: &str| State::post(&inbox, &waker, Msg::Work(Work::Busy(what.to_owned())));
        let done = match copy(&root, &say) { Ok(()) => Work::Copied, Err(why) => Work::Failed(why) };
        State::post(&inbox, &waker, Msg::Work(done));
    });
}

fn eject_now(s: &mut State) {
    let Kindle::Drive { root, .. } = s.kindle.clone() else { return };
    s.work = if eject(&root) { Work::Ejected } else { Work::Failed("Eject the Kindle from the computer, then unplug it.".into()) };
}

fn poll(s: &mut State, _: f64, _: &mut Tx) -> bool {
    let msgs: Vec<Msg> = std::mem::take(&mut *s.inbox.lock().unwrap());
    for msg in &msgs {
        match msg {
            Msg::Found(k) => {
                // A Kindle that disappears after an eject is the expected unplug.
                if *k == Kindle::Missing && s.work == Work::Ejected { continue; }
                s.kindle = k.clone();
            }
            Msg::Work(w) => s.work = w.clone(),
        }
    }
    !msgs.is_empty()
}

/// One detector thread: looks for the Kindle each second and reports changes only.
fn setup(s: &mut State, waker: Waker) {
    s.waker = Some(waker.clone());
    let inbox = s.inbox.clone();
    std::thread::spawn(move || {
        let mut last = None;
        loop {
            let now = find();
            if last.as_ref() != Some(&now) { State::post(&inbox, &Some(waker.clone()), Msg::Found(now.clone())); last = Some(now); }
            std::thread::sleep(Duration::from_secs(1));
        }
    });
}

static FONTS: &[&[u8]] = &[include_bytes!("../assets/NotoSans-Regular.ttf"), include_bytes!("../assets/NotoSans-Bold.ttf")];

fn main() {
    // `--copy DRIVE` copies and checks without a window, for scripts and for its own test.
    let args: Vec<String> = std::env::args().collect();
    if let [_, flag, drive] = args.as_slice() && flag == "--copy" {
        let done = copy(Path::new(drive), &|what| println!("{what}"));
        match done { Ok(()) => println!("Copied and checked."), Err(why) => { eprintln!("{why}"); std::process::exit(1) } }
        return;
    }
    // Windows: the icon build.rs puts in the executable. The macOS bundle carries its own.
    #[cfg(windows)]
    rune::set_app_icon_resource(1);
    rune::run(AppSpec {
        fonts: FONTS,
        families: ("Noto Sans", "ui-monospace"),
        setup: Some(setup),
        poll: Some(poll),
        min_size: Some((440.0, 560.0)),
        ..AppSpec::new("ereaderOS installer", (480.0, 600.0), || State {
            kindle: Kindle::Missing, work: Work::Idle, inbox: Arc::default(), waker: None,
        }, view)
    });
}

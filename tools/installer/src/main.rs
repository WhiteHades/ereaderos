//! ereaderOS installer: puts ereaderOS on a Kindle Paperwhite 4 from Windows, macOS or Linux.
//! It finds the Kindle, checks it, copies the ereaderOS folder and verifies every byte, then
//! waits until ereaderOS answers on the USB cable. The install itself runs on the Kindle, from
//! KUAL, as the guide describes.

#![forbid(unsafe_code)]
// A window, not a console window, on Windows.
#![cfg_attr(windows, windows_subsystem = "windows")]

use rune::{AppSpec, Color, Cx, El, Icon, TextStyle, Tx, Waker, col, el, icon, row, text};
use rune_kit::{Button, ButtonVariant, ControlSize, Kit, PaletteSeed, Progress};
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
const ADD_DEVICE: &str = "https://ereaderos.org/contribute/add-a-device/";
/// What KUAL's Describe this Kindle writes, and install writes when it stops on an unsupported Kindle.
const DESCRIBED: &str = "ereaderos-this-kindle.txt";

// The ereaderOS mark, as in assets/ereaderos-logo.svg: an e whose crossbar runs on like a line of text.
static LOGO: Icon = Icon {
    name: "ereaderos",
    view: 35.1,
    body: r#"<g transform="translate(-8.8 -6.95)"><path d="M11.8 24.5H41M36.2 24.5c0-7-5.4-12.5-12.2-12.5S11.8 17.5 11.8 24.5 17.3 37 24.3 37c4.3 0 7.6-1.6 10-4.6" fill="none" stroke="currentColor" stroke-width="5.4" stroke-linecap="round" stroke-linejoin="round"/></g>"#,
};

// The ereaderOS palette: white page, black ink; the kit derives the grays.
const PAGE: Color = gray(1.0);
const INK: Color = gray(0.0);
const fn gray(v: f32) -> Color { Color { r: v, g: v, b: v, a: 1.0 } }
// The ereaderOS type scale: a large regular title, body text, and body text in bold.
const TITLE: TextStyle = TextStyle::new(30.0, 400.0);
const BODY: TextStyle = TextStyle::new(15.0, 400.0);
const STRONG: TextStyle = TextStyle::new(15.0, 700.0);

#[derive(Clone, PartialEq)]
enum Kindle {
    Missing,
    /// A Kindle drive: its folder, free megabytes, whether KUAL is on it, and the description
    /// KUAL's Describe this Kindle left when this Kindle is not supported yet.
    Drive { root: PathBuf, free_mb: u64, kual: bool, described: Option<String> },
    /// A Kindle already running ereaderOS, by the name it gives on LocalSend.
    Running(String),
}

#[derive(Clone, PartialEq)]
enum Work { Idle, Busy(String, Option<f32>), Copied, Ejected, Failed(String) }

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
            let described = std::fs::read_to_string(root.join(DESCRIBED)).ok().filter(|d| !d.trim().is_empty());
            return Kindle::Drive { root: root.to_path_buf(), free_mb: disk.available_space() >> 20, kual, described };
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
fn package(say: &dyn Fn(&str, Option<f32>)) -> Result<Vec<u8>, String> {
    let mut places = vec![std::env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf))];
    places.push(std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(|h| PathBuf::from(h).join("Downloads")));
    for dir in places.into_iter().flatten() {
        if let Ok(bytes) = std::fs::read(dir.join(ZIP)) {
            say("Checking the download", None);
            if let Ok(sum) = std::fs::read_to_string(dir.join(format!("{ZIP}.sha256"))) {
                if !sum.starts_with(&sha256(&bytes)) { return Err("The download is damaged. Download it again.".into()); }
            }
            return Ok(bytes);
        }
    }
    say("Downloading ereaderOS", None);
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
    say("Checking the download", None);
    let sum = String::from_utf8(get(&format!("{DOWNLOAD}.sha256"))?).unwrap_or_default();
    if !sum.starts_with(&sha256(&bytes)) { return Err("The download is damaged. Try again.".into()); }
    Ok(bytes)
}

/// Unpacks the extension beside the old one, verifies every file against its list,
/// syncs it, then swaps it in: a pulled cable never leaves half a folder.
fn copy(root: &Path, say: &dyn Fn(&str, Option<f32>)) -> Result<(), String> {
    if !root.join("documents").is_dir() || !root.join("system").is_dir() { return Err("This is not a Kindle drive.".into()); }
    let bytes = package(say)?;
    let mut zip = zip::ZipArchive::new(std::io::Cursor::new(bytes)).map_err(|_| "The download is damaged. Try again.")?;
    let total = (0..zip.len()).filter_map(|i| zip.by_index_raw(i).ok().map(|e| e.size())).sum::<u64>().max(1);
    let mut done = 0u64;
    say("Copying to the Kindle", Some(0.0));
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
        // In 1 MB steps, so the bar moves through the 50 MB system image too.
        let mut chunk = vec![0u8; 1 << 20];
        loop {
            let got = entry.read(&mut chunk).map_err(|_| "The download is damaged. Try again.")?;
            if got == 0 { break; }
            out.write_all(&chunk[..got]).map_err(full)?;
            done += got as u64;
            say("Copying to the Kindle", Some(done as f32 / total as f32));
        }
        out.sync_all().map_err(full)?;
    }
    say("Checking the copy", Some(0.0));
    let sums = std::fs::read_to_string(new.join("payload/SHA256SUMS")).map_err(|_| "The copy is incomplete. Try again.")?;
    let lines = sums.lines().count().max(1);
    for (n, line) in sums.lines().enumerate() {
        say("Checking the copy", Some(n as f32 / lines as f32));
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
    #[cfg_attr(not(windows), allow(unused_mut))] // only Windows sets a flag on it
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

/// The ereaderOS look on the kit: white page and black ink, or the reverse when the computer is dark.
fn kit(dark: bool) -> Kit {
    let (bg, fg) = if dark { (INK, PAGE) } else { (PAGE, INK) };
    let mut k = Kit::from_palette(PaletteSeed { bg, fg, accent: fg });
    k.radius.md = 12.0;
    k
}

/// One step: a filled dot when done, a ring when not yet, its title, what it says, and what it is doing.
fn step(k: &Kit, n: &str, title: &str, note: &str, done: bool, busy: Option<f32>) -> El {
    let (ink, soft) = (k.c.std_text, k.c.text_weak);
    let dot = el().size(14.0, 14.0).radius(7.0).border(2.0, ink).fill(if done { ink } else { k.c.bg_base });
    let mut words = col().grow(1.0).shrink().gap(6.0)
        .child(text(format!("{n}  {title}")).font(STRONG).color(ink))
        .child(text(note.to_owned()).font(BODY).color(soft).w_full().wrap());
    if let Some(v) = busy { words = words.child(Progress::new(Some(v)).build(k)); }
    row().w_full().gap(16.0).py(14.0).border_sides([0.0, 0.0, 1.0, 0.0], k.c.border_weak)
        .child(col().pt(5.0).child(dot))
        .child(words)
}

fn view(s: &State, cx: &mut Cx<State>) -> El {
    let k = kit(cx.system_dark());
    let described = match &s.kindle { Kindle::Drive { described: Some(d), .. } => Some(d.clone()), _ => None };
    let (found, checked) = match &s.kindle {
        Kindle::Missing => ("Connect the Kindle with a USB cable that carries data.".to_owned(), None),
        Kindle::Drive { described: Some(_), .. } => ("Kindle found.".to_owned(),
            Some("ereaderOS does not run on this Kindle yet. Its description is ready to share, so it can be added.".to_owned())),
        Kindle::Drive { kual, free_mb, .. } => ("Kindle found.".to_owned(), Some(if !kual {
            "This Kindle is not jailbroken yet. Follow the jailbreak guide, then connect it again.".to_owned()
        } else if *free_mb < NEED_MB {
            format!("Free {} MB on the Kindle, then connect it again.", NEED_MB - free_mb)
        } else { "Jailbroken, with room for ereaderOS.".to_owned() })),
        Kindle::Running(name) => (format!("{name} runs ereaderOS."), Some("Nothing to check.".to_owned())),
    };
    let ready = described.is_none() && matches!(&s.kindle, Kindle::Drive { kual: true, free_mb, .. } if *free_mb >= NEED_MB);
    let running = matches!(s.kindle, Kindle::Running(_));
    let copied = matches!(s.work, Work::Copied | Work::Ejected) || running;
    let (copy_note, busy) = match &s.work {
        Work::Idle if running => ("Nothing to copy.".to_owned(), None),
        Work::Idle if described.is_some() => ("Nothing to copy until ereaderOS runs on this Kindle.".to_owned(), None),
        Work::Idle => ("The installer copies one folder to the Kindle and checks every file.".to_owned(), None),
        Work::Busy(what, Some(v)) => (format!("{what}… {:.0}%", v * 100.0), Some(*v)),
        Work::Busy(what, None) => (format!("{what}…"), None),
        Work::Copied | Work::Ejected => ("Copied and checked.".to_owned(), None),
        Work::Failed(why) => (why.clone(), None),
    };
    let finish = if running { "Done. Send books with LocalSend.".to_owned() }
        else if described.is_some() { "Copy the description, then share it as the guide to adding a Kindle says.".to_owned() }
        else if s.work == Work::Ejected { "Unplug the Kindle. Open KUAL, choose ereaderOS, then Install ereaderOS. This window says when it runs.".to_owned() }
        else { "On the Kindle: KUAL, then ereaderOS, then Install ereaderOS.".to_owned() };

    let main = |label: &str| Button::new(label).variant(ButtonVariant::Contrast).control_size(ControlSize::ExtraLarge);
    let action = if let Some(d) = described {
        main("Copy the description").on_press_tx(move |_: &mut State, tx: &mut Tx| tx.copy(d.clone())).build(&k).key("copy-description")
    } else if running { main("Close").on_press(|_: &mut State| std::process::exit(0)).build(&k).key("done") }
        else if s.work == Work::Copied { main("Eject the Kindle").on_press(eject_now).build(&k).key("eject") }
        else if matches!(s.work, Work::Busy(..)) || s.work == Work::Ejected { el() }
        else if ready { main("Copy ereaderOS").on_press(copy_now).build(&k).key("copy") }
        else if matches!(s.kindle, Kindle::Drive { kual: false, .. }) { main("Open the jailbreak guide").on_press(|_: &mut State| open(JAILBREAK)).build(&k).key("jailbreak") }
        else { el() };
    let help: (&str, &'static str) = if matches!(s.kindle, Kindle::Drive { described: Some(_), .. }) { ("How a Kindle is added", ADD_DEVICE) } else { ("Help", GUIDE) };

    col().w_full().h_full().padding(32.0).gap(8.0).fill(k.c.bg_base)
        .child(row().gap(10.0).items_center().child(icon(&LOGO, 30.0).color(k.c.std_text)).child(text("ereaderOS").font(TITLE).color(k.c.std_text)))
        .child(text("for Kindle Paperwhite 4").font(BODY).color(k.c.text_weak))
        .child(col().w_full().pt(16.0)
            .child(step(&k, "1", "Connect", &found, s.kindle != Kindle::Missing, None))
            .child(step(&k, "2", "Check", checked.as_deref().unwrap_or("Waiting for the Kindle."), ready || running || copied, None))
            .child(step(&k, "3", "Copy", &copy_note, copied, busy))
            .child(step(&k, "4", "Install on the Kindle", &finish, running, None)))
        .child(el().grow(1.0))
        .child(row().w_full().gap(12.0).child(action).child(el().grow(1.0))
            .child(Button::new(help.0).variant(ButtonVariant::Outline).control_size(ControlSize::ExtraLarge).on_press(move |_: &mut State| open(help.1)).build(&k).key("help")))
}

fn copy_now(s: &mut State) {
    let Kindle::Drive { root, .. } = s.kindle.clone() else { return };
    s.work = Work::Busy("Starting".into(), None);
    let (inbox, waker) = (s.inbox.clone(), s.waker.clone());
    std::thread::spawn(move || {
        let say = |what: &str, v: Option<f32>| State::post(&inbox, &waker, Msg::Work(Work::Busy(what.to_owned(), v)));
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
        let done = copy(Path::new(drive), &|what, v| if v.is_none_or(|v| v == 0.0) { println!("{what}") });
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

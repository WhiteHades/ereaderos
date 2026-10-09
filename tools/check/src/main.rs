#![forbid(unsafe_code)]

use std::env;
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Write};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt};
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicBool, Ordering},
};
use std::thread;
use std::time::{Duration, Instant};

const ADAPTER_SHA: &str = include_str!("../adapter.sha256");
const TOOL_PINS: &str = include_str!("../tool-pins.txt");
const PYTHON: &str = "/usr/bin/python3.14";
const TIMEOUT: &str = "/usr/bin/timeout";
const KILL: &str = "/usr/bin/kill";
const SHA: &str = "/usr/bin/sha256sum";
const BWRAP: &str = "/usr/bin/bwrap";
const INNER_ENV: &str = "EREADEROS_CI_NAMESPACE";
const RECIPE_SHA: &str = "93e7e503d18a9e90cf1183791d835267c2eef53511c61f40f9a499bead69c880";

fn quoted(value: &str) -> String {
    let mut out = String::from("\"");
    for ch in value.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c < '\u{20}' => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}
fn strings(values: &[String]) -> String {
    format!(
        "[{}]",
        values
            .iter()
            .map(|x| quoted(x))
            .collect::<Vec<_>>()
            .join(",")
    )
}
fn text(path: &Path) -> Result<String, String> {
    path.to_str()
        .map(str::to_owned)
        .ok_or_else(|| "non-UTF8 path unsupported".into())
}
fn plain(command: &mut Command) {
    command
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("LC_ALL", "C")
        .env("TZ", "UTC")
        .stdin(Stdio::null());
}
fn digest(path: &Path) -> Result<String, String> {
    let mut cmd = Command::new(TIMEOUT);
    cmd.args(["--signal=TERM", "--kill-after=1s", "5s", SHA, "--"])
        .arg(path)
        .stdout(Stdio::piped())
        .stderr(Stdio::null());
    plain(&mut cmd);
    let mut child = cmd.spawn().map_err(|e| e.to_string())?;
    let mut data = Vec::new();
    child
        .stdout
        .take()
        .ok_or("missing digest pipe")?
        .take(4096)
        .read_to_end(&mut data)
        .map_err(|e| e.to_string())?;
    let status = child.wait().map_err(|e| e.to_string())?;
    let output = String::from_utf8(data).map_err(|e| e.to_string())?;
    let hash = output.get(..64).ok_or("truncated digest")?;
    if !status.success()
        || !hash
            .bytes()
            .all(|c| c.is_ascii_hexdigit() && !c.is_ascii_uppercase())
        || output.as_bytes().get(64) != Some(&b' ')
    {
        return Err("digest utility failed".into());
    }
    Ok(hash.into())
}
fn check_file(path: &Path, expected: &str, bytes: Option<u64>) -> Result<(), String> {
    let meta = fs::symlink_metadata(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if !meta.is_file()
        || fs::canonicalize(path).map_err(|e| e.to_string())? != path
        || bytes.is_some_and(|n| n != meta.len())
        || digest(path)? != expected
    {
        return Err(format!("source/tool identity mismatch: {}", path.display()));
    }
    Ok(())
}
fn local_identity() -> Result<(), String> {
    for row in TOOL_PINS.lines() {
        let fields = row.split_whitespace().collect::<Vec<_>>();
        if fields.len() != 3 {
            return Err("compiled tool pin invalid".into());
        }
        let size = fields[1].parse::<u64>().map_err(|e| e.to_string())?;
        check_file(Path::new(fields[2]), fields[0], Some(size))?;
    }
    check_file(
        &Path::new(env!("CARGO_MANIFEST_DIR")).join("host_adapter.py"),
        ADAPTER_SHA.trim(),
        None,
    )
}
#[derive(Default)]
struct Captured {
    prefix: Vec<u8>,
    observed: u64,
    eof: bool,
    error: Option<String>,
}
fn drain<T: Read + Send + 'static>(
    mut stream: T,
    cap: usize,
    overflow: Arc<AtomicBool>,
) -> Arc<Mutex<Captured>> {
    let shared = Arc::new(Mutex::new(Captured::default()));
    let target = shared.clone();
    thread::spawn(move || {
        let mut buffer = [0u8; 8192];
        loop {
            match stream.read(&mut buffer) {
                Ok(0) => {
                    target.lock().expect("capture lock").eof = true;
                    break;
                }
                Ok(n) => {
                    let mut state = target.lock().expect("capture lock");
                    state.observed = state.observed.saturating_add(n as u64);
                    let retained = n.min(cap - state.prefix.len());
                    state.prefix.extend_from_slice(&buffer[..retained]);
                    if state.observed > cap as u64 {
                        overflow.store(true, Ordering::Relaxed);
                    }
                }
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                Err(e) => {
                    let mut state = target.lock().expect("capture lock");
                    state.error = Some(e.to_string());
                    state.eof = true;
                    break;
                }
            }
        }
    });
    shared
}
fn signal_group(pid: u32, signal: &str) -> Result<(), String> {
    let mut cmd = Command::new(TIMEOUT);
    cmd.args([
        "--signal=TERM",
        "--kill-after=1s",
        "2s",
        KILL,
        "--signal",
        signal,
        "--",
    ])
    .arg(format!("-{pid}"))
    .stdout(Stdio::null())
    .stderr(Stdio::null());
    plain(&mut cmd);
    let status = cmd.status().map_err(|e| e.to_string())?;
    if status.success() {
        Ok(())
    } else {
        Err(format!("group {signal} utility exit {status}"))
    }
}
fn exclusive(path: &Path, bytes: &[u8]) -> Result<(), String> {
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(path)
        .map_err(|e| e.to_string())?;
    file.write_all(bytes)
        .and_then(|_| file.sync_all())
        .map_err(|e| e.to_string())
}
struct Job {
    name: String,
    argv: Vec<String>,
    seconds: u64,
    cap: usize,
}
struct ResultRow {
    json: String,
    passed: bool,
}
fn run_job(job: Job, index: usize, output: &Path) -> Result<ResultRow, String> {
    let begin = Instant::now();
    let mut cmd = Command::new(TIMEOUT);
    cmd.args(["--signal=TERM", "--kill-after=2s"])
        .arg(format!("{}s", job.seconds))
        .args(&job.argv);
    cmd.process_group(0)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    plain(&mut cmd);
    let mut child = cmd.spawn().map_err(|e| e.to_string())?;
    let pid = child.id();
    let overflow = Arc::new(AtomicBool::new(false));
    let stdout = drain(
        child.stdout.take().ok_or("missing stdout")?,
        job.cap,
        overflow.clone(),
    );
    let stderr = drain(
        child.stderr.take().ok_or("missing stderr")?,
        job.cap,
        overflow.clone(),
    );
    let mut forced = false;
    let mut signal_errors = Vec::new();
    let mut reaped = false;
    let mut status = None;
    let hard_deadline = Duration::from_secs(job.seconds + 4);
    loop {
        if let Some(value) = child.try_wait().map_err(|e| e.to_string())? {
            status = Some(value);
            reaped = true;
            break;
        }
        if !forced && (overflow.load(Ordering::Relaxed) || begin.elapsed() > hard_deadline) {
            forced = true;
            if let Err(e) = signal_group(pid, "TERM") {
                signal_errors.push(e);
            }
            thread::sleep(Duration::from_millis(100));
            if let Err(e) = signal_group(pid, "KILL") {
                signal_errors.push(e);
            }
        }
        if begin.elapsed() > hard_deadline + Duration::from_secs(4) {
            break;
        }
        thread::sleep(Duration::from_millis(10));
    }
    let pipe_begin = Instant::now();
    let mut pipe_cleanup = false;
    loop {
        if stdout.lock().map_err(|e| e.to_string())?.eof
            && stderr.lock().map_err(|e| e.to_string())?.eof
        {
            break;
        }
        if !pipe_cleanup && pipe_begin.elapsed() > Duration::from_millis(200) {
            // A successful direct exit with an inherited pipe still open cannot pass.
            pipe_cleanup = true;
            if let Err(e) = signal_group(pid, "KILL") {
                signal_errors.push(e);
            }
        }
        if pipe_begin.elapsed() > Duration::from_secs(3) {
            break;
        }
        thread::sleep(Duration::from_millis(10));
    }
    let out = stdout.lock().map_err(|e| e.to_string())?;
    let err = stderr.lock().map_err(|e| e.to_string())?;
    let log_overflow = overflow.load(Ordering::Relaxed);
    let pipes_complete = out.eof && err.eof && out.error.is_none() && err.error.is_none();
    let exit = status.as_ref().and_then(|x| x.code());
    let signal = status.as_ref().and_then(|x| x.signal());
    let passed = status.is_some_and(|x| x.success())
        && reaped
        && pipes_complete
        && !log_overflow
        && !forced
        && !pipe_cleanup
        && signal_errors.is_empty();
    let stdout_name = format!("{index:02}-{}.stdout.log", job.name);
    let stderr_name = format!("{index:02}-{}.stderr.log", job.name);
    exclusive(&output.join(&stdout_name), &out.prefix)?;
    exclusive(&output.join(&stderr_name), &err.prefix)?;
    let stdout_sha = digest(&output.join(&stdout_name))?;
    let stderr_sha = digest(&output.join(&stderr_name))?;
    let state = if passed {
        "passed"
    } else if log_overflow {
        "log_limit"
    } else if exit == Some(124) || exit == Some(137) || forced {
        "timed_out_or_terminated"
    } else {
        "failed"
    };
    let log = |name: &str, hash: &str, value: &Captured| {
        format!(
            "{{\"file\":{},\"sha256\":{},\"retained_bytes\":{},\"observed_bytes\":{},\"eof\":{},\"read_error\":{}}}",
            quoted(name),
            quoted(hash),
            value.prefix.len(),
            value.observed,
            value.eof,
            value.error.as_ref().map_or("null".into(), |x| quoted(x))
        )
    };
    let json = format!(
        "{{\"name\":{},\"argv\":{},\"status\":{},\"passed\":{},\"exit\":{},\"signal\":{},\"supervisor_pid\":{},\"elapsed_ms\":{},\"timeout_seconds\":{},\"log_cap_bytes\":{},\"log_overflow\":{},\"direct_child_reaped\":{},\"pipes_complete\":{},\"pipe_cleanup_required\":{},\"signal_errors\":{},\"stdout\":{},\"stderr\":{}}}",
        quoted(&job.name),
        strings(&job.argv),
        quoted(state),
        passed,
        exit.map_or("null".into(), |x| x.to_string()),
        signal.map_or("null".into(), |x| x.to_string()),
        pid,
        begin.elapsed().as_millis(),
        job.seconds,
        job.cap,
        log_overflow,
        reaped,
        pipes_complete,
        pipe_cleanup,
        strings(&signal_errors),
        log(&stdout_name, &stdout_sha, &out),
        log(&stderr_name, &stderr_sha, &err)
    );
    Ok(ResultRow { json, passed })
}
fn adapter_job(name: &str, root: &Path, output: &Path, expected_sha: &str) -> Result<Job, String> {
    Ok(Job {
        name: name.into(),
        seconds: if name == "preflight" { 60 } else { 300 },
        cap: if name == "preflight" {
            1024 * 1024
        } else {
            4 * 1024 * 1024
        },
        argv: vec![
            PYTHON.into(),
            "-I".into(),
            "-B".into(),
            text(&Path::new(env!("CARGO_MANIFEST_DIR")).join("host_adapter.py"))?,
            "--mode".into(),
            name.into(),
            "--root".into(),
            text(root)?,
            if name == "structure" { "--expected-catalog-sha" } else { "--plan-sha" }.into(),
            expected_sha.into(),
            "--output".into(),
            text(&output.join("image-output"))?,
        ],
    })
}
#[cfg(feature = "e2e-fixtures")]
fn fixture_job(name: &str, output: &Path) -> Result<Job, String> {
    let code = match name {
        "fixture-ok" => "print('fixed fixture success')",
        "fixture-namespace-failure" => "raise SystemExit(99)",
        "fixture-setsid-grandchild" => {
            "import os,signal,time,sys;signal.signal(signal.SIGTERM,signal.SIG_IGN);p=os.fork();\nif p==0:\n os.setsid();open(sys.argv[1],'w').write(str(os.getpid()));time.sleep(60)\nelse:time.sleep(60)"
        }
        "fixture-sandbox-contract" => {
            "import pathlib,sys,json,errno;p=pathlib.Path(sys.argv[1]);p.write_text('output write');readonly=False\ntry:\n pathlib.Path(sys.argv[2]).open('ab').close()\nexcept OSError as e:readonly=e.errno in (errno.EROFS,errno.EACCES)\ndev=pathlib.Path('/proc/net/dev').read_text().splitlines()[2:];network=all(x.split(':')[0].strip()=='lo' for x in dev);print(json.dumps(dict(output_writable=p.read_text()=='output write',source_readonly=readonly,network_absent=network)))"
        }
        "fixture-exit" => "raise SystemExit(7)",
        "fixture-timeout" => "import time;time.sleep(60)",
        "fixture-grandchild" => {
            "import os,signal,time,sys;signal.signal(signal.SIGTERM,signal.SIG_IGN);p=os.fork();\nif p==0:\n open(sys.argv[1],'w').write(str(os.getpid()));time.sleep(60)\nelse:time.sleep(60)"
        }
        "fixture-held-pipe" => {
            "import os,time,sys;p=os.fork();\nif p==0:\n open(sys.argv[1],'w').write(str(os.getpid()));time.sleep(60)\nelse:os._exit(0)"
        }
        "fixture-stdout-overflow" => "import os;\nwhile True:os.write(1,b'x'*8192)",
        "fixture-stderr-overflow" => "import os;\nwhile True:os.write(2,b'x'*8192)",
        "fixture-both-overflow" => {
            "import os;\nwhile True:os.write(1,b'x'*8192);os.write(2,b'x'*8192)"
        }
        "fixture-bytes" => "import os;os.write(1,b'\\xff\\x00\"\\\\\\n')",
        _ => return Err("unknown fixture check".into()),
    };
    Ok(Job {
        name: name.into(),
        argv: vec![
            PYTHON.into(),
            "-I".into(),
            "-B".into(),
            "-c".into(),
            code.into(),
            text(&output.join("descendant.pid"))?,
            text(&Path::new(env!("CARGO_MANIFEST_DIR")).join("host_adapter.py"))?,
        ],
        seconds: 1,
        cap: 16384,
    })
}
fn supported(name: &str) -> bool {
    if matches!(name, "preflight" | "image-inspect" | "structure") {
        return true;
    }
    #[cfg(feature = "e2e-fixtures")]
    if matches!(
        name,
        "fixture-ok"
            | "fixture-namespace-failure"
            | "fixture-setsid-grandchild"
            | "fixture-sandbox-contract"
            | "fixture-exit"
            | "fixture-timeout"
            | "fixture-grandchild"
            | "fixture-held-pipe"
            | "fixture-stdout-overflow"
            | "fixture-stderr-overflow"
            | "fixture-both-overflow"
            | "fixture-bytes"
    ) {
        return true;
    }
    false
}
struct Options {
    root: PathBuf,
    output: PathBuf,
    check: Option<String>,
    plan_sha: String,
    catalog_sha: Option<String>,
}
impl Options {
    fn identity_fields(&self) -> String {
        match &self.catalog_sha {
            Some(sha) => format!("\"expected_plan_sha256\":null,\"expected_catalog_sha256\":{}", quoted(sha)),
            None => format!("\"expected_plan_sha256\":{}", quoted(&self.plan_sha)),
        }
    }
}
fn empty_owned_output(output: &Path) -> Result<(), String> {
    let meta = fs::symlink_metadata(output).map_err(|e| e.to_string())?;
    let status = fs::read_to_string("/proc/self/status").map_err(|e| e.to_string())?;
    let uid = status.lines().find_map(|line| line.strip_prefix("Uid:"))
        .and_then(|line| line.split_whitespace().nth(1))
        .ok_or("missing effective UID")?.parse::<u32>().map_err(|e| e.to_string())?;
    if !meta.is_dir() || meta.mode() & 0o7777 != 0o700 || meta.uid() != uid
        || fs::canonicalize(output).map_err(|e| e.to_string())? != output
        || fs::read_dir(output).map_err(|e| e.to_string())?.next().is_some()
    {
        return Err("inner output must be empty canonical owned0700 directory".into());
    }
    Ok(())
}
fn namespace_marker() -> Result<bool, String> {
    let Some(marker) = env::var_os(INNER_ENV) else { return Ok(false); };
    let marker = marker.to_str().ok_or("invalid internal marker encoding")?;
    let expected = marker.strip_prefix("v3:").ok_or("invalid internal marker type")?;
    if expected.len() != 64 || !expected.bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c)) {
        return Err("invalid internal marker digest".into());
    }
    let stat = fs::read_to_string("/proc/self/stat").map_err(|e| e.to_string())?;
    let tail = stat.rsplit_once(") ").ok_or("invalid process identity")?.1;
    if tail.split_whitespace().nth(1) != Some("1") || std::process::id() <= 1
        || fs::read_link("/proc/1/exe").map_err(|e| e.to_string())? != Path::new(BWRAP)
    {
        return Err("internal marker requires actual pinned bwrap PID1 parent".into());
    }
    local_identity()?;
    let parent = fs::metadata("/proc/1/exe").map_err(|e| e.to_string())?;
    let pinned = fs::metadata(BWRAP).map_err(|e| e.to_string())?;
    if parent.dev() != pinned.dev() || parent.ino() != pinned.ino() {
        return Err("PID1 differs from pinned bwrap executable".into());
    }
    let executable = fs::canonicalize(env::current_exe().map_err(|e| e.to_string())?).map_err(|e| e.to_string())?;
    let loaded = fs::metadata("/proc/self/exe").map_err(|e| e.to_string())?;
    let selected = fs::metadata(&executable).map_err(|e| e.to_string())?;
    if loaded.dev() != selected.dev() || loaded.ino() != selected.ino() || digest(&executable)? != expected {
        return Err("internal marker executable identity mismatch".into());
    }
    // Only the supported outer entry certifies the reviewed mount/network flags.
    Ok(true)
}
fn failure_receipt(opt: &Options, phase: &str, error: &str) -> Result<(), String> {
    let report = format!("{{\"schema\":\"ereaderos.local-ci-result.v1\",\"scope\":{},\"phase\":{},{},\"passed\":false,\"status\":\"failed\",\"jobs\":[],\"errors\":[{}],\"physical_qualification\":false,\"publication_approved\":false}}\n", quoted(if opt.catalog_sha.is_some() { "catalog-structure-host" } else { "curated-active-host" }), quoted(phase), opt.identity_fields(), quoted(error));
    exclusive(&opt.output.join("report.json"), report.as_bytes())
}
fn outer_launch(args: &[String], opt: &Options) -> Result<i32, String> {
    let identity = local_identity().and_then(|_| {
        if let Some(sha) = &opt.catalog_sha {
            return check_file(&opt.root.join("build/catalog.json"), sha, None);
        }
        check_file(&opt.root.join("scripts/assemble_native_image.py"), RECIPE_SHA, None)?;
        check_file(&opt.root.join("build/kindle-paperwhite-4/inputs/plan.json"), &opt.plan_sha, None)
    });
    fs::DirBuilder::new().mode(0o700).create(&opt.output).map_err(|e| e.to_string())?;
    if let Err(error) = identity {
        failure_receipt(opt, "outer-input-identity", &error)?;
        return Ok(1);
    }
    let executable = fs::canonicalize(env::current_exe().map_err(|e| e.to_string())?).map_err(|e| e.to_string())?;
    let loaded = fs::metadata("/proc/self/exe").map_err(|e| e.to_string())?;
    let selected = fs::metadata(&executable).map_err(|e| e.to_string())?;
    if loaded.dev() != selected.dev() || loaded.ino() != selected.ino() {
        failure_receipt(opt, "outer-executable-identity", "loaded executable differs from relaunch path")?;
        return Ok(1);
    }
    let marker = format!("v3:{}", digest(&executable)?);
    let mut argv = ["--die-with-parent", "--unshare-pid", "--unshare-net", "--ro-bind", "/", "/", "--proc", "/proc", "--dev", "/dev", "--remount-ro", "/dev", "--bind"].map(str::to_owned).to_vec();
    argv.extend([text(&opt.output)?, text(&opt.output)?, "--chdir".into(), text(&opt.root)?, "--setenv".into(), INNER_ENV.into(), marker]);
    #[cfg(feature = "e2e-fixtures")]
    if opt.check.as_deref() == Some("fixture-namespace-failure") {
        argv.extend(["--ro-bind".into(), text(&opt.output.join("namespace-missing.path"))?, "/namespace-missing".into()]);
    }
    argv.push(text(&executable)?);
    argv.extend_from_slice(args);
    let mut command = Command::new(BWRAP);
    command.args(&argv);
    plain(&mut command);
    let begin = Instant::now();
    let mut child = match command.spawn() {
        Ok(child) => child,
        Err(error) => {
            failure_receipt(opt, "outer-namespace-lifetime", &format!("bwrap spawn failed: {error}"))?;
            return Ok(1);
        }
    };
    let pid = child.id();
    let status = loop {
        if let Some(status) = child.try_wait().map_err(|e| e.to_string())? { break status; }
        if begin.elapsed() > Duration::from_secs(900) {
            child.kill().map_err(|e| e.to_string())?;
            break child.wait().map_err(|e| e.to_string())?;
        }
        thread::sleep(Duration::from_millis(10));
    };
    let terminal = opt.output.join("report.json");
    let report_present = fs::symlink_metadata(&terminal).is_ok_and(|m| m.is_file());
    let passed = status.success() && report_present;
    let launch = format!("{{\"schema\":\"local-ci-namespace-launch.v1\",\"argv\":{},\"host_bwrap_pid\":{},\"exit_code\":{},\"signal\":{},\"passed\":{},\"terminal_report_present\":{},\"no_fallback\":true,\"scope\":\"supported normal outer entry; arbitrary foreign wrappers not certified\"}}\n", strings(&argv), pid, status.code().map_or("null".into(), |x| x.to_string()), status.signal().map_or("null".into(), |x| x.to_string()), passed, report_present);
    exclusive(&opt.output.join("namespace-launch.json"), launch.as_bytes())?;
    if !report_present {
        failure_receipt(opt, "outer-namespace-lifetime", "namespace failed or terminal report absent")?;
    }
    Ok(if passed { 0 } else { 1 })
}
fn options(args: &[String], inner: bool) -> Result<Options, String> {
    if args.first().map(String::as_str) != Some("run") {
        return Err("expected list or run".into());
    }
    let mut seen = std::collections::BTreeSet::new();
    let mut root = Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .and_then(Path::parent)
        .ok_or("crate root")?
        .to_path_buf();
    let mut output = None;
    let mut check = None;
    let mut plan_sha = None;
    let mut catalog_sha = None;
    for pair in args[1..].chunks(2) {
        if pair.len() != 2 || !seen.insert(&pair[0]) {
            return Err("missing or duplicate option".into());
        }
        match pair[0].as_str() {
            "--root" => root = PathBuf::from(&pair[1]),
            "--output" => output = Some(PathBuf::from(&pair[1])),
            "--plan-sha" => {
                if pair[1].len() != 64
                    || !pair[1].bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
                {
                    return Err("expected lowercase64hex plan SHA".into());
                }
                plan_sha = Some(pair[1].clone());
            }
            "--expected-catalog-sha" => {
                if pair[1].len() != 64
                    || !pair[1].bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
                {
                    return Err("expected lowercase64hex catalog SHA".into());
                }
                catalog_sha = Some(pair[1].clone());
            }
            "--profile" => {
                if pair[1] != "active" {
                    return Err("unknown profile".into());
                }
            }
            "--check" => {
                if !supported(&pair[1]) {
                    return Err("unknown check".into());
                }
                check = Some(pair[1].clone());
            }
            _ => return Err("unknown option".into()),
        }
    }
    let structure = check.as_deref() == Some("structure");
    if (structure && (catalog_sha.is_none() || plan_sha.is_some()))
        || (!structure && (plan_sha.is_none() || catalog_sha.is_some()))
        || (seen.contains(&String::from("--profile")) && check.is_some()) {
        return Err("expected plan SHA and one selection".into());
    }
    let output = output.ok_or("--output required")?;
    if !root.is_absolute() || fs::canonicalize(&root).map_err(|e| e.to_string())? != root {
        return Err("project root must be canonical absolute path".into());
    }
    let parent = output.parent().ok_or("output parent")?;
    if !output.is_absolute()
        || !output.starts_with(root.join(".tmp"))
        || fs::canonicalize(parent).map_err(|e| e.to_string())? != parent
        || (!inner && fs::symlink_metadata(&output).is_ok())
    {
        return Err("output must be fresh canonical owned .tmp directory".into());
    }
    if inner {
        empty_owned_output(&output)?;
    }
    Ok(Options {
        root,
        output,
        check,
        plan_sha: plan_sha.unwrap_or_default(),
        catalog_sha,
    })
}
fn execute(args: &[String]) -> Result<i32, String> {
    if args == ["list"] {
        println!(
            "preflight: early registered source/input/tool identity; defers full stage/archive\nimage-inspect: current full image/ABI/module closure, host only\nstructure: catalog/profile/layout/input pins, host only; no build or boot execution\nnot-enrolled: compiler/client builds, bootstrap suites, device, installer, suspend, deployment, history"
        );
        return Ok(0);
    }
    let inner = namespace_marker()?;
    let opt = options(args, inner)?;
    if !inner {
        return outer_launch(args, &opt);
    }
    local_identity()?;
    let begin = Instant::now();
    let mut jobs = Vec::new();
    let mut passed = true;
    let mut errors = Vec::new();
    let fixture = opt
        .check
        .as_ref()
        .is_some_and(|x| x.starts_with("fixture-"));
    let selected = opt.check.clone().unwrap_or_else(|| "active".into());
    let names = if fixture {
        vec![selected.as_str()]
    } else if selected == "structure" {
        vec!["structure"]
    } else if selected == "preflight" {
        vec!["preflight"]
    } else {
        vec!["preflight", "image-inspect", "preflight"]
    };
    for (index, name) in names.iter().enumerate() {
        if let Err(e) = local_identity() {
            passed = false;
            errors.push(e);
            break;
        }
        #[cfg(feature = "e2e-fixtures")]
        let job = if fixture {
            fixture_job(name, &opt.output)
        } else {
            adapter_job(name, &opt.root, &opt.output, opt.catalog_sha.as_deref().unwrap_or(&opt.plan_sha))
        };
        #[cfg(not(feature = "e2e-fixtures"))]
        let job = adapter_job(name, &opt.root, &opt.output, opt.catalog_sha.as_deref().unwrap_or(&opt.plan_sha));
        match job.and_then(|j| run_job(j, index, &opt.output)) {
            Ok(row) => {
                passed = row.passed;
                jobs.push(row.json);
                if !passed {
                    break;
                }
            }
            Err(e) => {
                passed = false;
                errors.push(e);
                break;
            }
        }
    }
    if let Err(e) = local_identity() {
        passed = false;
        errors.push(e);
    }
    let report = format!(
        "{{\"schema\":\"ereaderos.local-ci-result.v1\",\"scope\":{},\"selection\":{},\"root\":{},{},\"adapter_sha256\":{},\"status\":{},\"passed\":{},\"elapsed_ms\":{},\"execution\":\"sequential-fail-fast\",\"jobs\":[{}],\"errors\":{},\"not_enrolled\":[\"compiler/client builds\",\"bootstrap suites\",\"device\",\"installer\",\"suspend\",\"deployment\",\"unregistered history\"],\"physical_qualification\":false,\"publication_approved\":false}}\n",
        quoted(if selected == "structure" {
            "catalog-structure-host"
        } else if fixture {
            "process-boundary-fixture"
        } else {
            "curated-active-host"
        }),
        quoted(&selected),
        quoted(&text(&opt.root)?),
        opt.identity_fields(),
        quoted(ADAPTER_SHA.trim()),
        quoted(if passed { "passed" } else { "failed" }),
        passed,
        begin.elapsed().as_millis(),
        jobs.join(","),
        strings(&errors)
    );
    exclusive(&opt.output.join("report.pending.json"), report.as_bytes())?;
    fs::rename(
        opt.output.join("report.pending.json"),
        opt.output.join("report.json"),
    )
    .map_err(|e| e.to_string())?;
    File::open(&opt.output)
        .and_then(|f| f.sync_all())
        .map_err(|e| e.to_string())?;
    println!("{}", opt.output.join("report.json").display());
    Ok(if passed { 0 } else { 1 })
}
fn main() {
    match execute(&env::args().skip(1).collect::<Vec<_>>()) {
        Ok(code) => std::process::exit(code),
        Err(error) => {
            eprintln!("refused: {error}");
            std::process::exit(2);
        }
    }
}

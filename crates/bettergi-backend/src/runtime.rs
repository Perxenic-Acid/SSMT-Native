use crate::{
    policy::Policy,
    settings::{self, BetterGiSettings},
};
use serde_json::{json, Value};
use std::{
    collections::HashSet,
    fs,
    path::{Path, PathBuf},
    process::{Command, Stdio},
    thread,
    time::{Duration, SystemTime, UNIX_EPOCH},
};
use sysinfo::{ProcessRefreshKind, RefreshKind, System};

#[cfg(windows)]
use std::os::windows::process::CommandExt;

#[cfg(windows)]
const CREATE_NO_WINDOW: u32 = 0x0800_0000;
#[cfg(windows)]
const CREATE_NEW_PROCESS_GROUP: u32 = 0x0000_0200;

#[cfg(windows)]
mod win_window {
    use std::collections::HashSet;

    type Hwnd = *mut std::ffi::c_void;
    type Lparam = isize;
    type Bool = i32;

    #[link(name = "user32")]
    extern "system" {
        fn EnumWindows(
            cb: unsafe extern "system" fn(Hwnd, Lparam) -> Bool,
            lparam: Lparam,
        ) -> Bool;
        fn GetWindowThreadProcessId(hwnd: Hwnd, pid: *mut u32) -> u32;
        fn IsWindowVisible(hwnd: Hwnd) -> Bool;
    }

    struct SearchState<'a> {
        pids: &'a HashSet<u32>,
        found: bool,
    }

    unsafe extern "system" fn enum_cb(hwnd: Hwnd, lparam: Lparam) -> Bool {
        let state = &mut *(lparam as *mut SearchState<'_>);
        if IsWindowVisible(hwnd) == 0 {
            return 1;
        }
        let mut pid: u32 = 0;
        GetWindowThreadProcessId(hwnd, &mut pid);
        if state.pids.contains(&pid) {
            state.found = true;
            return 0;
        }
        1
    }

    pub fn has_visible_window_for_pids(pids: &HashSet<u32>) -> bool {
        if pids.is_empty() {
            return false;
        }
        let mut state = SearchState { pids, found: false };
        unsafe {
            EnumWindows(enum_cb, (&mut state as *mut SearchState<'_>) as Lparam);
        }
        state.found
    }
}

pub fn game_executable(context: &Value, payload: &Value) -> Result<String, String> {
    let raw = payload["launchContext"]["gameExecutable"]
        .as_str()
        .or_else(|| context["gameExecutable"].as_str())
        .ok_or("缺少目标游戏可执行文件路径")?;
    let file_name = Path::new(raw)
        .file_name()
        .and_then(|n| n.to_str())
        .ok_or("无效的游戏可执行文件路径")?;
    Ok(file_name.to_string())
}

pub fn supports_game(policy: &Policy, exe_name: &str) -> bool {
    policy
        .processes
        .iter()
        .any(|allowed| allowed.eq_ignore_ascii_case(exe_name))
}

fn matching_process_pids(exe_name: &str) -> HashSet<u32> {
    let mut sys = System::new_with_specifics(
        RefreshKind::new().with_processes(ProcessRefreshKind::new()),
    );
    sys.refresh_processes_specifics(ProcessRefreshKind::new());
    sys.processes()
        .iter()
        .filter(|(_, p)| p.name().eq_ignore_ascii_case(exe_name))
        .map(|(pid, _)| pid.as_u32())
        .collect()
}

pub fn is_process_running(exe_name: &str) -> bool {
    !matching_process_pids(exe_name).is_empty()
}

fn has_visible_game_window(exe_name: &str) -> bool {
    let pids = matching_process_pids(exe_name);
    #[cfg(windows)]
    {
        win_window::has_visible_window_for_pids(&pids)
    }
    #[cfg(not(windows))]
    {
        !pids.is_empty()
    }
}

fn pending_token_path(context: &Value) -> Result<PathBuf, String> {
    Ok(settings::game_data_dir(context)?.join("pending-launch.token"))
}

fn new_token() -> String {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    format!("{}-{}", std::process::id(), nanos)
}

fn strip_extended_prefix(path: &Path) -> PathBuf {
    let s = path.to_string_lossy();
    if let Some(stripped) = s.strip_prefix(r"\\?\") {
        PathBuf::from(stripped)
    } else {
        path.to_path_buf()
    }
}

fn spawn_bettergi_now(root: &Path, exe: &Path, args: &[String]) -> Result<(), String> {
    let clean_root = strip_extended_prefix(root);
    let clean_exe = strip_extended_prefix(exe);
    if let Ok(dry_log) = std::env::var("SSMT_BETTERGI_DRY_RUN_LOG") {
        let record = json!({
            "cwd": clean_root.to_string_lossy(),
            "executable": clean_exe.to_string_lossy(),
            "args": args,
        });
        fs::write(&dry_log, record.to_string())
            .map_err(|e| format!("写入干跑记录失败：{e}"))?;
        return Ok(());
    }
    let mut cmd = Command::new(&clean_exe);
    cmd.current_dir(&clean_root)
        .args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    #[cfg(windows)]
    {
        cmd.creation_flags(CREATE_NEW_PROCESS_GROUP);
    }
    cmd.spawn()
        .map_err(|e| format!("启动 BetterGI 失败：{e}"))?;
    Ok(())
}

fn spawn_delayed_helper(
    token_file: &Path,
    token: &str,
    delay_seconds: u64,
    target_game_exe: &str,
    root: &Path,
    exe: &Path,
    args: &[String],
) -> Result<(), String> {
    let self_exe = std::env::current_exe()
        .map_err(|e| format!("获取插件后台自身路径失败：{e}"))?;
    let mut cmd = Command::new(self_exe);
    cmd.arg("--delayed-launch")
        .arg(token_file)
        .arg(token)
        .arg(delay_seconds.to_string())
        .arg(target_game_exe)
        .arg(strip_extended_prefix(root))
        .arg(strip_extended_prefix(exe))
        .arg("--")
        .args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    #[cfg(windows)]
    {
        cmd.creation_flags(CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP);
    }
    cmd.spawn()
        .map_err(|e| format!("启动延迟拉起辅助进程失败：{e}"))?;
    Ok(())
}

fn token_matches(token_file: &Path, expected_token: &str) -> bool {
    fs::read_to_string(token_file)
        .ok()
        .as_deref()
        .map(str::trim)
        == Some(expected_token)
}

pub fn run_delayed_launch_helper(args: &[String]) -> i32 {
    // args: ["--delayed-launch", token_file, token, delay_secs, target_game_exe, root, exe, "--", cli_args...]
    if args.len() < 8 || args[7] != "--" {
        return 2;
    }
    let token_file = PathBuf::from(&args[1]);
    let expected_token = &args[2];
    let delay_secs: u64 = match args[3].parse() {
        Ok(v) => v,
        Err(_) => return 2,
    };
    let target_game_exe = &args[4];
    let root = PathBuf::from(&args[5]);
    let exe = PathBuf::from(&args[6]);
    let cli_args = &args[8..];

    // 阶段 1：等待目标游戏（如 YuanShen.exe）真正创建出可见窗口（最长 90 秒），
    // 确保 BetterGI 的 FindGenshinImpactHandle() 能立即命中已启动的游戏窗口，
    // 不会因 LinkedStartEnabled=true 误判游戏未启动而重复拉起第二个游戏进程。
    let max_wait_ms = 90_000u64;
    let mut waited_ms = 0u64;
    let mut window_ready = false;
    while waited_ms < max_wait_ms {
        if !token_matches(&token_file, expected_token) {
            return 0;
        }
        if has_visible_game_window(target_game_exe) {
            window_ready = true;
            break;
        }
        thread::sleep(Duration::from_millis(250));
        waited_ms += 250;
    }
    if !window_ready {
        let _ = fs::remove_file(&token_file);
        return 0;
    }

    // 阶段 2：窗口出现后再按用户配置的额外延迟等待，让游戏与 3Dmigoto 完成初始化。
    let total_ms = delay_secs.saturating_mul(1000);
    let mut elapsed = 0u64;
    while elapsed < total_ms {
        let step = (total_ms - elapsed).min(250);
        thread::sleep(Duration::from_millis(step));
        elapsed += step;
        if !token_matches(&token_file, expected_token) {
            return 0;
        }
    }
    if !token_matches(&token_file, expected_token) || !has_visible_game_window(target_game_exe) {
        let _ = fs::remove_file(&token_file);
        return 0;
    }
    let _ = fs::remove_file(&token_file);
    if spawn_bettergi_now(&root, &exe, cli_args).is_ok() {
        0
    } else {
        1
    }
}

pub fn status_read(context: &Value) -> Result<Value, String> {
    let policy = Policy::load(context)?;
    let current_settings = settings::load(context)?;
    let dep = policy.dependency_root(context);
    let running = is_process_running(&policy.executable);
    let (ready, path, error, bettergi_config) = match dep {
        Ok(root) => {
            let cfg = policy.inspect_config(&root);
            (
                true,
                Some(strip_extended_prefix(&root).to_string_lossy().into_owned()),
                None,
                Some(cfg),
            )
        }
        Err(err) => (false, None, Some(err), None),
    };
    Ok(json!({
        "ready": ready,
        "path": path,
        "error": error,
        "running": running,
        "executable": policy.executable,
        "processes": policy.processes,
        "bettergiConfig": bettergi_config,
        "settings": current_settings,
    }))
}

pub fn launch_describe(context: &Value, payload: &Value) -> Result<Value, String> {
    let policy = Policy::load(context)?;
    let exe_name = game_executable(context, payload)?;
    if !supports_game(&policy, &exe_name) {
        return Ok(json!({ "exports": {}, "launch": null }));
    }
    let current_settings = settings::load(context)?;
    if !current_settings.auto_launch {
        return Ok(json!({ "exports": {}, "launch": null }));
    }
    let _ = policy.dependency_root(context)?;
    Ok(json!({
        "exports": {},
        "launch": {
            "priority": 10,
            "resources": ["companion.bettergi"]
        }
    }))
}

pub fn launch_prepare(context: &Value, payload: &Value) -> Result<Value, String> {
    let policy = Policy::load(context)?;
    let exe_name = game_executable(context, payload)?;
    if !supports_game(&policy, &exe_name) {
        return Err(format!("BetterGI 不支持目标游戏进程：{exe_name}"));
    }
    let current_settings = settings::load(context)?;
    let _ = current_settings.build_cli_args()?;
    let root = policy.dependency_root(context)?;
    let _ = policy.executable_path(&root)?;
    let mut log_sources = Vec::new();
    if let Some(log_path) = policy.latest_log_file(&root) {
        log_sources.push(json!({
            "name": "BetterGI",
            "path": strip_extended_prefix(&log_path).to_string_lossy(),
        }));
    }
    Ok(json!({
        "dlls": [],
        "environment": {},
        "requiredLaunchArgs": [],
        "excludedLaunchArgs": [],
        "logSources": log_sources,
    }))
}

pub fn launch_commit(context: &Value, payload: &Value) -> Result<Value, String> {
    let policy = Policy::load(context)?;
    let current_settings = settings::load(context)?;
    if !current_settings.auto_launch {
        return Ok(json!({ "launched": false, "skipped": true, "reason": "disabled" }));
    }
    let target_game_exe = game_executable(context, payload)?;
    let root = policy.dependency_root(context)?;
    let exe = policy.executable_path(&root)?;
    let cli_args = current_settings.build_cli_args()?;
    if current_settings.skip_if_running && is_process_running(&policy.executable) {
        return Ok(json!({ "launched": false, "skipped": true, "reason": "already_running" }));
    }

    let token_file = pending_token_path(context)?;
    if std::env::var_os("SSMT_BETTERGI_DRY_RUN_LOG").is_some() {
        let _ = fs::remove_file(&token_file);
        spawn_bettergi_now(&root, &exe, &cli_args)?;
        return Ok(json!({
            "launched": true,
            "delayedSeconds": 0,
            "args": cli_args,
        }));
    }

    let token = new_token();
    fs::write(&token_file, &token).map_err(|e| format!("写入延迟启动令牌失败：{e}"))?;
    spawn_delayed_helper(
        &token_file,
        &token,
        current_settings.delay_seconds,
        &target_game_exe,
        &root,
        &exe,
        &cli_args,
    )?;
    Ok(json!({
        "launched": true,
        "waitForGameWindow": true,
        "delayedSeconds": current_settings.delay_seconds,
        "args": cli_args,
    }))
}

pub fn launch_cancel(context: &Value) -> Result<Value, String> {
    if let Ok(token_file) = pending_token_path(context) {
        let _ = fs::remove_file(token_file);
    }
    Ok(Value::Null)
}

pub fn action_launch(context: &Value, payload: &Value) -> Result<Value, String> {
    let policy = Policy::load(context)?;
    let root = policy.dependency_root(context)?;
    let exe = policy.executable_path(&root)?;
    let mut effective: BetterGiSettings = settings::load(context)?;
    if let Some(override_mode) = payload.get("mode") {
        if let Ok(mode) = serde_json::from_value(override_mode.clone()) {
            effective.mode = mode;
        }
    }
    let cli_args = effective.build_cli_args()?;
    spawn_bettergi_now(&root, &exe, &cli_args)?;
    Ok(json!({
        "launched": true,
        "args": cli_args,
    }))
}

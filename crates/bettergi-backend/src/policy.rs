use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::{
    fs,
    path::{Component, Path, PathBuf},
    time::SystemTime,
};

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct Policy {
    pub schema_version: u32,
    pub processes: Vec<String>,
    pub dependency: String,
    pub executable: String,
    pub config_path: String,
    pub log_dir: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct BetterGiConfigSummary {
    pub config_found: bool,
    pub linked_start_enabled: Option<bool>,
    pub auto_enter_game_enabled: Option<bool>,
    pub install_path: Option<String>,
}

pub fn canonical_path(path: &Path) -> Result<PathBuf, String> {
    fs::canonicalize(path).map_err(|e| format!("无法解析路径 {}: {e}", path.display()))
}

pub fn validate_relative_path(relative: &str) -> Result<(), String> {
    if relative.is_empty() || relative.contains('\0') || relative.contains(':') {
        return Err(format!("非法相对路径：{relative}"));
    }
    let path = Path::new(relative);
    if path.is_absolute() {
        return Err(format!("禁止绝对路径：{relative}"));
    }
    for component in path.components() {
        match component {
            Component::Normal(_) => {}
            _ => return Err(format!("禁止越界路径段：{relative}")),
        }
    }
    Ok(())
}

pub fn checked_child(root: &Path, relative: &str) -> Result<PathBuf, String> {
    validate_relative_path(relative)?;
    let root = canonical_path(root)?;
    let target = canonical_path(&root.join(relative))?;
    if !target.starts_with(&root) {
        return Err(format!("路径越出允许目录：{relative}"));
    }
    Ok(target)
}

impl Policy {
    pub fn load(context: &Value) -> Result<Self, String> {
        let package_root = context["packageRoot"]
            .as_str()
            .ok_or("缺少插件包目录")?;
        let policy_path = checked_child(Path::new(package_root), "host/bettergi.json")?;
        let text = fs::read_to_string(&policy_path)
            .map_err(|e| format!("读取 BetterGI 策略失败：{e}"))?;
        let policy: Self = serde_json::from_str(&text)
            .map_err(|e| format!("BetterGI 策略格式无效：{e}"))?;
        if policy.schema_version != 1 || policy.processes.is_empty() {
            return Err("不支持的 BetterGI 策略版本或进程白名单为空".into());
        }
        if policy.dependency.is_empty()
            || !policy.dependency.bytes().all(|b| {
                b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b'.')
            })
        {
            return Err("BetterGI 外部依赖标识无效".into());
        }
        for rel in [&policy.executable, &policy.config_path, &policy.log_dir] {
            validate_relative_path(rel)?;
        }
        for proc_name in &policy.processes {
            validate_relative_path(proc_name)?;
            if proc_name.contains(['/', '\\']) {
                return Err(format!("目标进程必须是文件名：{proc_name}"));
            }
        }
        Ok(policy)
    }

    pub fn dependency_root(&self, context: &Value) -> Result<PathBuf, String> {
        let dep = &context["externalDependencies"][&self.dependency];
        if dep["status"].as_str() != Some("ready") {
            return Err("BetterGI 目录尚未就绪，请先在插件详情的外部资源中选择包含 BetterGI.exe 的目录".into());
        }
        let raw = dep["path"].as_str().ok_or("缺少 BetterGI 目录路径")?;
        let root = canonical_path(Path::new(raw))?;
        let exe = checked_child(&root, &self.executable)?;
        if !exe.is_file() {
            return Err(format!("未在所选目录中找到 {}", self.executable));
        }
        Ok(root)
    }

    pub fn executable_path(&self, root: &Path) -> Result<PathBuf, String> {
        let exe = checked_child(root, &self.executable)?;
        if !exe.is_file() {
            return Err(format!("未找到 BetterGI 主程序：{}", self.executable));
        }
        Ok(exe)
    }

    pub fn inspect_config(&self, root: &Path) -> BetterGiConfigSummary {
        let path = match checked_child(root, &self.config_path) {
            Ok(p) if p.is_file() => p,
            _ => {
                return BetterGiConfigSummary {
                    config_found: false,
                    linked_start_enabled: None,
                    auto_enter_game_enabled: None,
                    install_path: None,
                };
            }
        };
        let Ok(raw) = fs::read_to_string(&path) else {
            return BetterGiConfigSummary {
                config_found: false,
                linked_start_enabled: None,
                auto_enter_game_enabled: None,
                install_path: None,
            };
        };
        let cleaned = raw.trim_start_matches('\u{feff}');
        let Ok(val) = serde_json::from_str::<Value>(cleaned) else {
            return BetterGiConfigSummary {
                config_found: true,
                linked_start_enabled: None,
                auto_enter_game_enabled: None,
                install_path: None,
            };
        };
        let start_cfg = &val["genshinStartConfig"];
        BetterGiConfigSummary {
            config_found: true,
            linked_start_enabled: start_cfg["linkedStartEnabled"].as_bool(),
            auto_enter_game_enabled: start_cfg["autoEnterGameEnabled"].as_bool(),
            install_path: start_cfg["installPath"]
                .as_str()
                .map(|s| s.trim().to_string())
                .filter(|s| !s.is_empty()),
        }
    }

    pub fn latest_log_file(&self, root: &Path) -> Option<PathBuf> {
        let log_dir = checked_child(root, &self.log_dir).ok()?;
        if !log_dir.is_dir() {
            return None;
        }
        let mut best: Option<(SystemTime, PathBuf)> = None;
        for entry in fs::read_dir(&log_dir).ok()?.flatten() {
            let path = entry.path();
            if !path.is_file() {
                continue;
            }
            let is_log = path
                .extension()
                .and_then(|e| e.to_str())
                .is_some_and(|e| e.eq_ignore_ascii_case("log"));
            if !is_log {
                continue;
            }
            let Ok(canon) = canonical_path(&path) else { continue };
            if !canon.starts_with(root) {
                continue;
            }
            let modified = entry
                .metadata()
                .ok()
                .and_then(|m| m.modified().ok())
                .unwrap_or(SystemTime::UNIX_EPOCH);
            if best.as_ref().is_none_or(|(t, _)| modified > *t) {
                best = Some((modified, canon));
            }
        }
        best.map(|(_, p)| p)
    }
}

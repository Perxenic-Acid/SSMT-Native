use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::{
    fs,
    path::{Path, PathBuf},
};

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum LaunchMode {
    Start,
    Gui,
    StartOneDragon,
    StartGroups,
}

impl Default for LaunchMode {
    fn default() -> Self {
        Self::Start
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct BetterGiSettings {
    pub auto_launch: bool,
    pub mode: LaunchMode,
    pub one_dragon_config: String,
    pub group_names: Vec<String>,
    pub delay_seconds: u64,
    pub skip_if_running: bool,
}

impl Default for BetterGiSettings {
    fn default() -> Self {
        Self {
            auto_launch: true,
            mode: LaunchMode::Start,
            one_dragon_config: String::new(),
            group_names: Vec::new(),
            delay_seconds: 5,
            skip_if_running: true,
        }
    }
}

impl BetterGiSettings {
    pub fn normalize(mut self) -> Result<Self, String> {
        self.delay_seconds = self.delay_seconds.min(60);
        self.one_dragon_config = self.one_dragon_config.trim().to_string();
        if self.one_dragon_config.contains(['\0', '\r', '\n']) {
            return Err("一条龙配置名包含非法控制字符".into());
        }
        let mut cleaned_groups = Vec::new();
        for g in self.group_names {
            let trimmed = g.trim();
            if trimmed.is_empty() {
                continue;
            }
            if trimmed.contains(['\0', '\r', '\n']) {
                return Err("调度组名称包含非法控制字符".into());
            }
            cleaned_groups.push(trimmed.to_string());
        }
        self.group_names = cleaned_groups;
        Ok(self)
    }

    pub fn build_cli_args(&self) -> Result<Vec<String>, String> {
        match self.mode {
            LaunchMode::Gui => Ok(Vec::new()),
            LaunchMode::Start => Ok(vec!["start".into()]),
            LaunchMode::StartOneDragon => {
                let mut args = vec!["startOneDragon".into()];
                if !self.one_dragon_config.is_empty() {
                    args.push(self.one_dragon_config.clone());
                }
                Ok(args)
            }
            LaunchMode::StartGroups => {
                if self.group_names.is_empty() {
                    return Err("已选择“启动调度组”模式，但未填写任何调度组名称".into());
                }
                let mut args = Vec::with_capacity(1 + self.group_names.len());
                args.push("--startGroups".into());
                args.extend(self.group_names.iter().cloned());
                Ok(args)
            }
        }
    }
}

fn sanitize_game_key(game_name: &str) -> String {
    let mut out = String::new();
    for ch in game_name.chars() {
        if ch.is_ascii_alphanumeric() || matches!(ch, '-' | '_') {
            out.push(ch);
        } else {
            out.push_str(&format!("_{:x}_", ch as u32));
        }
    }
    if out.is_empty() {
        "default".into()
    } else {
        out
    }
}

pub fn game_data_dir(context: &Value) -> Result<PathBuf, String> {
    let data_root = context["dataRoot"].as_str().ok_or("缺少插件数据目录")?;
    let game_name = context["gameName"].as_str().unwrap_or("default");
    let dir = Path::new(data_root)
        .join("games")
        .join(sanitize_game_key(game_name));
    fs::create_dir_all(&dir).map_err(|e| format!("创建插件游戏数据目录失败：{e}"))?;
    Ok(dir)
}

pub fn load(context: &Value) -> Result<BetterGiSettings, String> {
    let dir = game_data_dir(context)?;
    let path = dir.join("settings.json");
    if !path.is_file() {
        return Ok(BetterGiSettings::default());
    }
    let text = fs::read_to_string(&path)
        .map_err(|e| format!("读取 BetterGI 插件配置失败：{e}"))?;
    let parsed: BetterGiSettings = serde_json::from_str(&text)
        .map_err(|e| format!("BetterGI 插件配置格式无效：{e}"))?;
    parsed.normalize()
}

pub fn save(context: &Value, payload: &Value) -> Result<BetterGiSettings, String> {
    let parsed: BetterGiSettings = serde_json::from_value(payload.clone())
        .map_err(|e| format!("BetterGI 配置参数无效：{e}"))?;
    let normalized = parsed.normalize()?;
    let dir = game_data_dir(context)?;
    let path = dir.join("settings.json");
    let tmp = dir.join(format!("settings.{}.tmp", std::process::id()));
    let body = serde_json::to_string_pretty(&normalized)
        .map_err(|e| format!("序列化配置失败：{e}"))?;
    fs::write(&tmp, body).map_err(|e| format!("写入临时配置失败：{e}"))?;
    if path.exists() {
        let _ = fs::remove_file(&path);
    }
    fs::rename(&tmp, &path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        format!("保存配置失败：{e}")
    })?;
    Ok(normalized)
}

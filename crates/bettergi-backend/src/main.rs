mod policy;
mod runtime;
mod settings;

use serde_json::{json, Value};
use std::io::{Read, Write};

fn dispatch(request: &Value) -> Result<Value, String> {
    if request["protocolVersion"].as_u64() != Some(1) {
        return Err("不支持的后台协议".into());
    }
    let context = request.get("context").ok_or("缺少宿主上下文")?;
    let method = request["method"].as_str().ok_or("缺少后台方法")?;
    let payload = &request["payload"];
    match method {
        "status.read" => runtime::status_read(context),
        "settings.read" => {
            let current = settings::load(context)?;
            Ok(serde_json::to_value(current).map_err(|e| e.to_string())?)
        }
        "settings.save" => {
            let saved = settings::save(context, payload)?;
            Ok(serde_json::to_value(saved).map_err(|e| e.to_string())?)
        }
        "action.launch" => runtime::action_launch(context, payload),
        "launch.describe" => runtime::launch_describe(context, payload),
        "launch.prepare" => runtime::launch_prepare(context, payload),
        "launch.commit" => runtime::launch_commit(context, payload),
        "launch.cancel" | "cancel" | "disabled" | "recover" => runtime::launch_cancel(context),
        _ => Err(format!("未知 BetterGI 后台方法：{method}")),
    }
}

fn main() {
    let argv: Vec<String> = std::env::args().collect();
    if argv.get(1).map(String::as_str) == Some("--delayed-launch") {
        std::process::exit(runtime::run_delayed_launch_helper(&argv[1..]));
    }

    let result = (|| {
        let mut input = Vec::new();
        std::io::stdin()
            .take(4 * 1024 * 1024 + 1)
            .read_to_end(&mut input)
            .map_err(|e| e.to_string())?;
        if input.len() > 4 * 1024 * 1024 {
            return Err("请求过大".into());
        }
        let request: Value = serde_json::from_slice(&input).map_err(|e| e.to_string())?;
        dispatch(&request)
    })();

    let output = match result {
        Ok(value) => json!({ "ok": true, "value": value }),
        Err(error) => json!({ "ok": false, "error": error }),
    };
    let _ = std::io::stdout().write_all(output.to_string().as_bytes());
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn make_fixture() -> (std::path::PathBuf, Value) {
        let root = std::env::temp_dir().join(format!(
            "ssmt-bettergi-unit-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let pkg = root.join("pkg");
        let bgi = root.join("bgi");
        let data = root.join("data");
        fs::create_dir_all(pkg.join("host")).unwrap();
        fs::create_dir_all(bgi.join("User")).unwrap();
        fs::create_dir_all(bgi.join("log")).unwrap();
        fs::create_dir_all(&data).unwrap();
        fs::write(
            pkg.join("host/bettergi.json"),
            r#"{"schemaVersion":1,"processes":["YuanShen.exe","GenshinImpact.exe"],"dependency":"bettergi","executable":"BetterGI.exe","configPath":"User/config.json","logDir":"log"}"#,
        )
        .unwrap();
        fs::write(bgi.join("BetterGI.exe"), b"fake exe").unwrap();
        fs::write(
            bgi.join("User/config.json"),
            r#"{"genshinStartConfig":{"linkedStartEnabled":true,"autoEnterGameEnabled":true}}"#,
        )
        .unwrap();
        fs::write(bgi.join("log/better-genshin-impact20261225.log"), b"ok").unwrap();
        let ctx = json!({
            "pluginId": "ssmt.bettergi.bridge",
            "pluginVersion": "0.1.0",
            "gameName": "原神",
            "gamePreset": "GIMI",
            "gameExecutable": "C:/Game/YuanShen.exe",
            "packageRoot": pkg.to_string_lossy(),
            "dataRoot": data.to_string_lossy(),
            "externalDependencies": {
                "bettergi": { "status": "ready", "path": bgi.to_string_lossy() }
            }
        });
        (root, ctx)
    }

    #[test]
    fn status_settings_and_launch_plan_work() {
        let (root, ctx) = make_fixture();
        let status = dispatch(&json!({
            "protocolVersion": 1,
            "method": "status.read",
            "event": false,
            "payload": null,
            "context": ctx,
        }))
        .unwrap();
        assert_eq!(status["ready"], true);
        assert_eq!(status["bettergiConfig"]["linkedStartEnabled"], true);

        let saved = dispatch(&json!({
            "protocolVersion": 1,
            "method": "settings.save",
            "event": false,
            "payload": {
                "autoLaunch": true,
                "mode": "startOneDragon",
                "oneDragonConfig": "每日一条龙",
                "groupNames": [],
                "delaySeconds": 8,
                "skipIfRunning": true
            },
            "context": ctx,
        }))
        .unwrap();
        assert_eq!(saved["mode"], "startOneDragon");
        assert_eq!(saved["delaySeconds"], 8);

        let desc = dispatch(&json!({
            "protocolVersion": 1,
            "method": "launch.describe",
            "event": true,
            "payload": {},
            "context": ctx,
        }))
        .unwrap();
        assert_eq!(desc["launch"]["resources"], json!(["companion.bettergi"]));

        let plan = dispatch(&json!({
            "protocolVersion": 1,
            "method": "launch.prepare",
            "event": true,
            "payload": {},
            "context": ctx,
        }))
        .unwrap();
        assert_eq!(plan["dlls"], json!([]));
        assert_eq!(plan["logSources"].as_array().unwrap().len(), 1);

        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn start_groups_requires_at_least_one_group() {
        let (root, ctx) = make_fixture();
        dispatch(&json!({
            "protocolVersion": 1,
            "method": "settings.save",
            "event": false,
            "payload": {
                "autoLaunch": true,
                "mode": "startGroups",
                "oneDragonConfig": "",
                "groupNames": [],
                "delaySeconds": 0,
                "skipIfRunning": false
            },
            "context": ctx,
        }))
        .unwrap();
        let err = dispatch(&json!({
            "protocolVersion": 1,
            "method": "launch.prepare",
            "event": true,
            "payload": {},
            "context": ctx,
        }))
        .unwrap_err();
        assert!(err.contains("调度组"));
        let _ = fs::remove_dir_all(root);
    }
}

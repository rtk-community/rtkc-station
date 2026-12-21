//! Browser-safe storage control: registered identifiers only, never arbitrary paths.
use serde::Deserialize;
use serde_json::{json, Value};
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Command {
    pub command: String,
    pub dataset: Option<String>,
    pub target: Option<String>,
    pub plan_token: Option<String>,
    pub confirmed: Option<bool>,
}
fn id(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 64
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}
fn token(s: &str) -> bool {
    s.len() == 64
        && s.bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}
impl Command {
    pub fn body(&self) -> anyhow::Result<Value> {
        let body = match self.command.as_str() {
            "status"
                if self.dataset.is_none()
                    && self.target.is_none()
                    && self.plan_token.is_none()
                    && self.confirmed.is_none() =>
            {
                json!({"command":"storage_status"})
            }
            "preview"
                if self.dataset.as_deref().is_some_and(id)
                    && self.target.as_deref().is_some_and(id)
                    && self.plan_token.is_none()
                    && self.confirmed.is_none() =>
            {
                json!({"command":"storage_preview","dataset":self.dataset,"target":self.target})
            }
            "apply"
                if self.dataset.is_none()
                    && self.target.is_none()
                    && self.plan_token.as_deref().is_some_and(token)
                    && self.confirmed == Some(true) =>
            {
                json!({"command":"storage_apply","plan_token":self.plan_token})
            }
            _ => anyhow::bail!("invalid storage command"),
        };
        Ok(body)
    }
}
fn phase(v: &Value) -> anyhow::Result<&str> {
    let s = v.as_str().ok_or_else(|| anyhow::anyhow!("missing phase"))?;
    anyhow::ensure!(
        matches!(
            s,
            "idle" | "intent" | "verified" | "switching" | "resuming" | "applied" | "uncertain"
        ),
        "invalid phase"
    );
    Ok(s)
}
pub fn safe_reply(command: &str, v: Value) -> anyhow::Result<Value> {
    match command {
        "status" => {
            let mut lists = Vec::new();
            for key in ["datasets", "targets"] {
                let entries = v[key]
                    .as_array()
                    .ok_or_else(|| anyhow::anyhow!("missing registry"))?;
                anyhow::ensure!(entries.len() <= 128, "registry budget");
                let mut seen = std::collections::BTreeSet::new();
                let mut out = Vec::new();
                for e in entries {
                    let keyid = e["id"]
                        .as_str()
                        .ok_or_else(|| anyhow::anyhow!("missing ID"))?;
                    anyhow::ensure!(id(keyid) && seen.insert(keyid), "invalid or duplicate ID");
                    // Use IDs as labels: never relay private host paths or adapter errors.
                    let mut item = json!({"id":keyid});
                    if key == "targets" {
                        anyhow::ensure!(e["kind"] == "ssd", "SSD target required");
                        item["kind"] = json!("ssd");
                        item["free_bytes"] = json!(e["free_bytes"]
                            .as_u64()
                            .ok_or_else(|| anyhow::anyhow!("missing capacity"))?);
                    }
                    out.push(item);
                }
                lists.push(out);
            }
            Ok(
                json!({"available":v["available"]==true,"phase":phase(&v["phase"])? ,"datasets":lists[0],"targets":lists[1]}),
            )
        }
        "preview" => {
            let t = v["plan_token"]
                .as_str()
                .ok_or_else(|| anyhow::anyhow!("missing plan"))?;
            anyhow::ensure!(token(t), "invalid plan");
            Ok(
                json!({"plan_token":t,"files":v["files"].as_u64().ok_or_else(||anyhow::anyhow!("missing file count"))?,"bytes":v["bytes"].as_u64().ok_or_else(||anyhow::anyhow!("missing byte count"))?}),
            )
        }
        "apply" => Ok(
            json!({"phase":phase(&v["phase"])? ,"original_retained":v["original_retained"]==true,"retry_allowed":false}),
        ),
        _ => anyhow::bail!("invalid storage command"),
    }
}
pub async fn request(c: &Command) -> anyhow::Result<Value> {
    let reply = crate::local_control::request_at("HOST_MAINTENANCE_SOCKET", c.body()?).await?;
    safe_reply(&c.command, reply["status"].clone())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rejects_paths_and_unconfirmed_application() {
        for v in [
            json!({"command":"preview","dataset":"../database","target":"ssd"}),
            json!({"command":"apply","plan_token":"a".repeat(64),"confirmed":false}),
            json!({"command":"status","target":"ssd"}),
        ] {
            assert!(serde_json::from_value::<Command>(v)
                .unwrap()
                .body()
                .is_err());
        }
    }
    #[test]
    fn never_exports_paths_or_secrets() {
        let v=safe_reply("status",json!({"available":true,"phase":"idle","datasets":[{"id":"archives","path":"PRIVATE","secret":"NEVER"}],"targets":[{"id":"ssd-one","kind":"ssd","free_bytes":500,"path":"PRIVATE"}]})).unwrap();
        assert!(!v.to_string().contains("PRIVATE"));
        assert!(!v.to_string().contains("NEVER"));
    }
}

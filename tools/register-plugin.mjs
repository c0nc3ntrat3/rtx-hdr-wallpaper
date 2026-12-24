// 在 Wallpaper Engine 的 config.json 里注册插件开关（可选，WE 通常会自动发现 plugins/ 下的新插件）
// 用法: node tools/register-plugin.mjs <config.json> <pluginKey> [enable|disable]
import fs from "node:fs";

const [cfgPath, key, mode = "enable"] = process.argv.slice(2);
if (!cfgPath || !key) {
  console.error("usage: node tools/register-plugin.mjs <config.json> <pluginKey> [enable|disable]");
  process.exit(2);
}

const json = JSON.parse(fs.readFileSync(cfgPath, "utf8"));

// 找到形如 { "steamid": { general: {...}, user: {...} } } 的配置节
const holders = Object.keys(json).filter((k) => !k.startsWith("?") && json[k] && typeof json[k] === "object");
const withUser = holders.find((k) => json[k].user);
const holderKey = withUser || holders[0];
if (!holderKey) {
  console.error("配置里没有可用的 steamid 节");
  process.exit(1);
}

const holder = json[holderKey];
if (!holder.user) {
  holder.user = {};
  console.log(`未发现 user 节，已在 "${holderKey}" 下新建（建议 WE 完全退出后再执行）`);
}

holder.user.plugins = holder.user.plugins || {};
const existed = Boolean(holder.user.plugins[key]);
holder.user.plugins[key] = { enabled: mode !== "disable" };

fs.writeFileSync(cfgPath, JSON.stringify(json, null, "\t"), "utf8");
console.log(
  JSON.stringify({ holderKey, existed, key, enabled: holder.user.plugins[key].enabled, plugins: holder.user.plugins }, null, 2)
);

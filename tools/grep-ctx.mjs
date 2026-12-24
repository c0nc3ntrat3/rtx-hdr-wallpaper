import fs from "node:fs";

const file = process.argv[2];
const kws = ["ledextensions", "plugins/", '"plugins"', "plugin"];
const s = fs.readFileSync(file, "utf8");

for (const kw of kws) {
  let i = -1;
  let n = 0;
  while ((i = s.indexOf(kw, i + 1)) >= 0 && n < 5) {
    n += 1;
    console.log(`=== ${kw} @${i} ===`);
    console.log(s.slice(Math.max(0, i - 240), i + 240).replace(/\s+/g, " "));
    console.log("");
  }
}

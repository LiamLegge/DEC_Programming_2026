// Starts both front ends in one terminal (cross-platform, no dependencies)
const { spawn } = require("child_process");
const path = require("path");

const apps = [
  { name: "citizen", dir: "Citizen", port: 8000 },
  { name: "ems", dir: "Government", port: 8100 },
];

const children = apps.map((a) => {
  const child = spawn(process.execPath, [path.join(__dirname, "..", "FrontEnd", a.dir, "serve.js")], {
    stdio: ["ignore", "pipe", "pipe"],
    env: { ...process.env, PORT: process.env[`PORT_${a.name.toUpperCase()}`] || String(a.port) },
  });
  const tag = (d) => d.toString().trimEnd().split("\n").forEach((l) => console.log(`[${a.name}] ${l}`));
  child.stdout.on("data", tag);
  child.stderr.on("data", tag);
  child.on("exit", (code) => { if (code) shutdown(code); });
  return child;
});

function shutdown(code = 0) {
  children.forEach((c) => c.kill());
  process.exit(code);
}
process.on("SIGINT", () => shutdown(0));
process.on("SIGTERM", () => shutdown(0));

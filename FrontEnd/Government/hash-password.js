// Usage: node hash-password.js <password>
// Prints EMS_PASSWORD_HASH and a fresh SESSION_SECRET for .env
const crypto = require("crypto");
const { hashPassword } = require("./auth");

const password = process.argv[2];
if (!password) {
  console.error("Usage: node hash-password.js <password>");
  process.exit(1);
}
console.log(`EMS_PASSWORD_HASH=${hashPassword(password)}`);
console.log(`SESSION_SECRET=${crypto.randomBytes(32).toString("hex")}`);

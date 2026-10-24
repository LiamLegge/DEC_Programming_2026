const crypto = require("crypto");

const SESSION_TTL_MS = 8 * 60 * 60 * 1000;
const COOKIE_NAME = "ems_session";
const MAX_FAILED_ATTEMPTS = 5;
const LOCKOUT_MS = 15 * 60 * 1000;

// Hash format: scrypt$<saltHex>$<hashHex>
function hashPassword(password) {
  const salt = crypto.randomBytes(16);
  const hash = crypto.scryptSync(password, salt, 64);
  return `scrypt$${salt.toString("hex")}$${hash.toString("hex")}`;
}

function verifyPassword(password, stored) {
  const [scheme, saltHex, hashHex] = String(stored || "").split("$");
  if (scheme !== "scrypt" || !saltHex || !hashHex) return false;
  const expected = Buffer.from(hashHex, "hex");
  const actual = crypto.scryptSync(password, Buffer.from(saltHex, "hex"), expected.length);
  return crypto.timingSafeEqual(actual, expected);
}

// `demo` adds a one-click "demo operator" sign-in for presentations; without it a
// real EMS_USER / EMS_PASSWORD_HASH is required.
const DEMO_USER = "demo";

function createAuth({ user, passwordHash, secret, secureCookie = false, demo = false }) {
  const hasPassword = Boolean(user && passwordHash);
  if (!hasPassword && !demo) throw new Error("EMS_USER and EMS_PASSWORD_HASH must be set, or DEMO_LOGIN=true (see .env.example)");
  const key = secret || crypto.randomBytes(32).toString("hex");
  const failures = new Map();
  // Used to keep timing similar when the username is wrong
  const dummyHash = hashPassword("dummy");

  const sign = (value) => crypto.createHmac("sha256", key).update(value).digest("base64url");

  function issueToken(name = user) {
    const payload = Buffer.from(JSON.stringify({ u: name, exp: Date.now() + SESSION_TTL_MS })).toString("base64url");
    return `${payload}.${sign(payload)}`;
  }

  function readToken(token) {
    const [payload, signature] = String(token || "").split(".");
    if (!payload || !signature) return null;
    const expected = Buffer.from(sign(payload));
    const given = Buffer.from(signature);
    if (expected.length !== given.length || !crypto.timingSafeEqual(expected, given)) return null;
    try {
      const data = JSON.parse(Buffer.from(payload, "base64url").toString("utf8"));
      const known = (hasPassword && data.u === user) || (demo && data.u === DEMO_USER);
      return known && data.exp > Date.now() ? data : null;
    } catch {
      return null;
    }
  }

  function getCookie(req, name) {
    for (const part of String(req.headers.cookie || "").split(";")) {
      const index = part.indexOf("=");
      if (index > 0 && part.slice(0, index).trim() === name) return part.slice(index + 1).trim();
    }
    return null;
  }

  const cookieAttributes = (maxAgeSeconds) =>
    `Path=/; HttpOnly; SameSite=Strict; Max-Age=${maxAgeSeconds}${secureCookie ? "; Secure" : ""}`;

  function isAuthenticated(req) {
    return readToken(getCookie(req, COOKIE_NAME)) !== null;
  }

  function lockedOut(ip) {
    const record = failures.get(ip);
    if (!record) return false;
    if (Date.now() - record.first > LOCKOUT_MS) {
      failures.delete(ip);
      return false;
    }
    return record.count >= MAX_FAILED_ATTEMPTS;
  }

  function recordFailure(ip) {
    const record = failures.get(ip);
    if (!record || Date.now() - record.first > LOCKOUT_MS) failures.set(ip, { count: 1, first: Date.now() });
    else record.count++;
  }

  // Returns { ok, locked, cookie }
  function login(ip, username, password) {
    if (lockedOut(ip)) return { ok: false, locked: true };
    const userMatches = hasPassword && typeof username === "string" &&
      username.length === user.length &&
      crypto.timingSafeEqual(Buffer.from(username), Buffer.from(user));
    const passwordMatches = verifyPassword(String(password ?? ""), userMatches ? passwordHash : dummyHash);
    if (userMatches && passwordMatches) {
      failures.delete(ip);
      return { ok: true, cookie: `${COOKIE_NAME}=${issueToken()}; ${cookieAttributes(SESSION_TTL_MS / 1000)}` };
    }
    recordFailure(ip);
    return { ok: false, locked: lockedOut(ip) };
  }

  const logoutCookie = () => `${COOKIE_NAME}=; ${cookieAttributes(0)}`;

  function demoLogin() {
    if (!demo) return { ok: false };
    return { ok: true, cookie: `${COOKIE_NAME}=${issueToken(DEMO_USER)}; ${cookieAttributes(SESSION_TTL_MS / 1000)}` };
  }

  return { isAuthenticated, login, logoutCookie, demoLogin, demo, hasPassword };
}

module.exports = { createAuth, hashPassword, verifyPassword };

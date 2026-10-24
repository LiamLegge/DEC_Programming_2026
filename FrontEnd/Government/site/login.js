const error = new URLSearchParams(location.search).get("error");
if (error) {
  const el = document.getElementById("login-error");
  el.textContent = error === "locked"
    ? "Too many failed attempts. Try again in 15 minutes."
    : "Incorrect username or password.";
  el.hidden = false;
}

// The server says which sign-in methods are on
fetch("/login/options").then((r) => r.json()).then((options) => {
  document.getElementById("demo-form").hidden = !options.demo;
  if (!options.password) {
    // No real account configured: only the demo button works
    const form = document.querySelector('form[action="/login"]');
    form.querySelectorAll("input, button").forEach((el) => { el.disabled = true; });
    const note = document.createElement("p");
    note.className = "hint";
    note.textContent = "No operator account is set up on this server (EMS_USER / EMS_PASSWORD_HASH in .env).";
    form.querySelector("h2").after(note);
  }
}).catch(() => {});

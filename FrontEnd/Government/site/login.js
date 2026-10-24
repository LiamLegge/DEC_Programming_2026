const error = new URLSearchParams(location.search).get("error");
if (error) {
  const el = document.getElementById("login-error");
  el.textContent = error === "locked"
    ? "Too many failed attempts. Try again in 15 minutes."
    : "Incorrect username or password.";
  el.hidden = false;
}

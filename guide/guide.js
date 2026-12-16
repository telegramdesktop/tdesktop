for (const pre of document.querySelectorAll("pre")) {
  const button = document.createElement("button");
  button.textContent = "Copy";
  button.onclick = async () => {
    const code = pre.querySelector("code");
    try {
      await navigator.clipboard.writeText(code.textContent);
      button.textContent = "Copied";
    } catch {
      const range = document.createRange();
      range.selectNodeContents(code);
      getSelection().removeAllRanges();
      getSelection().addRange(range);
      button.textContent = "Ctrl+C";
    }
    setTimeout(() => (button.textContent = "Copy"), 1800);
  };
  pre.append(button);
}
const links = [...document.querySelectorAll("aside a")];
function highlight() {
  const current =
    links
      .filter(
        (link) =>
          document.querySelector(link.hash).getBoundingClientRect().top <= 100,
      )
      .pop() || links[0];
  links.forEach((link) => link.classList.toggle("active", link === current));
}
addEventListener("scroll", highlight, { passive: true });
highlight();

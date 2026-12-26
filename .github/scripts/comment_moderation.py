import html
import json
import os
import re
import unicodedata
from pathlib import Path
from urllib.error import URLError
from urllib.request import Request, urlopen

REPOSITORY = "telegramdesktop/tdesktop"

FETCH = r"(?:iwr|irm|invoke-webrequest|invoke-restmethod|curl|wget|downloadstring)"
EVALUATE = r"(?:iex|invoke-expression)"
SHELL = r"(?:ba|da|z|k)?sh"
REMOTE_EXECUTION = re.compile(
    rf"\b{EVALUATE}\s*\(.{{0,160}}?\b{FETCH}\b"
    rf"|\b{FETCH}\b.{{0,512}}?\|\s*(?:/bin/)?(?:{SHELL}|{EVALUATE}|pwsh|powershell)\b"
    rf"|\b{SHELL}\s+-c\b.{{0,64}}?\b(?:curl|wget)\b"
    r"|\bmshta(?:\.exe)?\s+[\"']?https?://"
)
ENCODED = re.compile(
    r"\b(?:powershell|pwsh)(?:\.exe)?\b.{0,120}?\s-enc(?:odedcommand)?\s+[a-z0-9+/]{24}"
)
FORMATTED = re.compile(r"\{\d+\}.{0,100}?\s-f\b")
PROMPT = re.compile(
    r"\b(?:paste|run|execute|enter)\s+(?:this|the following|it|into|in|below)\b"
    r"|\bopen\s+(?:windows\s+)?(?:powershell|terminal|cmd|command prompt)\b"
)
DISABLE_PROTECTION = re.compile(
    r"\b(?:disable|turn off)\b.{0,40}?\b(?:defender|antivirus|anti-virus)\b"
)
WARNING = re.compile(
    r"\b(?:(?:do not|don't|don’t|never) (?:run|execute|paste|enter)|"
    r"is malware|malicious command|unsafe to run)\b"
)


def classify(body):
    text = unicodedata.normalize("NFKC", html.unescape(body)).casefold()
    text = "".join(c for c in text if unicodedata.category(c) != "Cf")
    full = " ".join(text.split())
    if not (REMOTE_EXECUTION.search(full) or ENCODED.search(full)):
        return "ignore"

    original = " ".join(
        word
        for line in text.splitlines()
        if not line.lstrip().startswith(">")
        for word in line.split()
    )
    if WARNING.search(original):
        return "review"
    remote = REMOTE_EXECUTION.search(original)
    encoded = ENCODED.search(original)
    if not (remote or encoded):
        return "review"

    score = 60
    if remote and FORMATTED.search(original):
        score += 40
    if PROMPT.search(original):
        score += 25
    if DISABLE_PROTECTION.search(original):
        score += 40
    return "hide" if score >= 80 else "review"


READ_COMMENT = """
query($id: ID!) {
  node(id: $id) {
    ... on IssueComment {
      repository { nameWithOwner }
      body
      isMinimized
      viewerCanMinimize
    }
  }
}
"""
HIDE_COMMENT = """
mutation($id: ID!) {
  minimizeComment(input: {subjectId: $id, classifier: SPAM}) {
    minimizedComment { isMinimized }
  }
}
"""


def graphql(query, node_id):
    payload = {"query": query, "variables": {"id": node_id}}
    request = Request(
        "https://api.github.com/graphql",
        data=json.dumps(payload).encode(),
        headers={
            "Authorization": "Bearer " + os.environ["GITHUB_TOKEN"],
            "Content-Type": "application/json",
        },
    )
    try:
        with urlopen(request, timeout=15) as response:
            result = json.load(response)
    except (URLError, TimeoutError, ValueError):
        raise SystemExit("GitHub GraphQL request failed.") from None
    errors = result.get("errors", [])
    if errors:
        if query == READ_COMMENT and all(e.get("type") == "NOT_FOUND" for e in errors):
            return {"node": None}
        raise SystemExit("GitHub GraphQL returned an error.")
    return result["data"]


def moderate(event):
    if event["repository"]["full_name"] != REPOSITORY:
        return
    if event["action"] not in ("created", "edited"):
        return
    comment = event["comment"]
    decision = classify(comment["body"])
    if decision == "ignore":
        return

    kind = "pull" if "pull_request" in event["issue"] else "issues"
    number = int(event["issue"]["number"])
    link = f"https://github.com/{REPOSITORY}/{kind}/{number}#issuecomment-{int(comment['id'])}"
    if decision == "review":
        print(f"::warning::Review possible dangerous instructions in {link}")
        return

    node_id = comment["node_id"]
    current = graphql(READ_COMMENT, node_id)["node"]
    if not current or current["isMinimized"] or current["body"] != comment["body"]:
        print(f"Skipped missing, hidden or edited comment {link}")
        return
    if current["repository"]["nameWithOwner"] != REPOSITORY:
        raise SystemExit("Unexpected repository for comment.")
    if not current["viewerCanMinimize"]:
        raise SystemExit(f"Token cannot hide comment {link}")
    result = graphql(HIDE_COMMENT, node_id)["minimizeComment"]
    if not result["minimizedComment"]["isMinimized"]:
        raise SystemExit(f"Failed to hide comment {link}")
    print(f"Hidden as spam: {link}")


if __name__ == "__main__":
    moderate(json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_bytes()))

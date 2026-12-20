"""Publish a compliance audit to the Actions summary, a PR or GitHub Issues."""

from __future__ import annotations

import hashlib
import json
import os
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    from compliance_audit import Finding


PR_REPORT_MARKER = "<!-- harken_quality_pr_report "
GITHUB_COMMENT_LIMIT = 65_536
STEP_SUMMARY_BYTES = 1024 * 1024
ISSUE_LABELS = ["qa", "qa/report/compliance"]

SEVERITY_LABELS = {
    "critical": "P0 critical",
    "high": "P1 high",
    "medium": "P2 medium",
    "low": "P3 low",
    "info": "info",
}
LABEL_DEFS = {
    "qa": ("0E8A16", "Quality automation finding or report."),
    "qa/report/compliance": ("D0D7DE", "Compliance audit finding."),
    "severity/critical": ("B60205", "Critical QA finding."),
    "severity/high": ("D93F0B", "High-severity QA finding."),
    "severity/medium": ("FBCA04", "Medium-severity QA finding."),
    "severity/low": ("C2E0C6", "Low-severity QA finding."),
    "severity/info": ("D0D7DE", "Informational QA finding."),
}


class PublishError(RuntimeError):
    pass


class GitHubClient:
    def __init__(self, *, repo: str, token: str, api_url: str = "https://api.github.com") -> None:
        if "/" not in repo:
            raise PublishError(f"Invalid GitHub repository identifier: {repo!r}")
        self.repo = repo
        self.token = token
        self.api_url = api_url.rstrip("/")

    def request(
        self,
        method: str,
        path_or_url: str,
        *,
        payload: dict[str, Any] | list[Any] | None = None,
        ok: tuple[int, ...] = (200, 201, 204),
    ) -> tuple[Any, dict[str, str]]:
        url = path_or_url if path_or_url.startswith("http") else f"{self.api_url}{path_or_url}"
        data = None
        headers = {
            "Accept": "application/vnd.github+json",
            "Authorization": f"Bearer {self.token}",
            "X-GitHub-Api-Version": "2022-11-28",
        }
        if payload is not None:
            data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            headers["Content-Type"] = "application/json; charset=utf-8"
        req = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=30) as response:
                body = response.read()
                response_headers = {k.lower(): v for k, v in response.headers.items()}
                if response.status not in ok:
                    raise PublishError(f"{method} {redact_url(url)} returned HTTP {response.status}")
                if response.status == 204 or not body:
                    return None, response_headers
                return json.loads(body.decode("utf-8")), response_headers
        except urllib.error.HTTPError as exc:
            detail = exc.read().decode("utf-8", errors="replace")
            raise PublishError(
                f"{method} {redact_url(url)} returned HTTP {exc.code}: {detail[:1000]}"
            ) from exc
        except urllib.error.URLError as exc:
            raise PublishError(f"{method} {redact_url(url)} failed: {exc}") from exc

    def paged(self, path: str) -> list[dict[str, Any]]:
        out: list[dict[str, Any]] = []
        next_url: str | None = path
        while next_url:
            data, headers = self.request("GET", next_url)
            if isinstance(data, list):
                out.extend(item for item in data if isinstance(item, dict))
            next_url = next_link(headers.get("link", ""))
        return out

    def ensure_label(self, name: str) -> None:
        color, description = LABEL_DEFS[name]
        payload = {"name": name, "color": color, "description": description}
        try:
            self.request("POST", f"/repos/{self.repo}/labels", payload=payload, ok=(201,))
        except PublishError as exc:
            if "HTTP 422" not in str(exc):
                raise

    def list_open_issues(self) -> list[dict[str, Any]]:
        query = urllib.parse.urlencode({"state": "open", "labels": ",".join(ISSUE_LABELS), "per_page": 100})
        return [
            issue
            for issue in self.paged(f"/repos/{self.repo}/issues?{query}")
            if "pull_request" not in issue
        ]

    def create_issue(self, title: str, body: str, labels: list[str]) -> None:
        self.request(
            "POST",
            f"/repos/{self.repo}/issues",
            payload={"title": title, "body": body, "labels": labels},
            ok=(201,),
        )

    def create_comment(self, number: int, body: str) -> None:
        self.request(
            "POST",
            f"/repos/{self.repo}/issues/{number}/comments",
            payload={"body": body},
            ok=(201,),
        )

    def list_comments(self, number: int) -> list[dict[str, Any]]:
        return self.paged(f"/repos/{self.repo}/issues/{number}/comments?per_page=100")

    def update_comment(self, comment_id: int, body: str) -> None:
        self.request(
            "PATCH",
            f"/repos/{self.repo}/issues/comments/{comment_id}",
            payload={"body": body},
        )


def redact_url(url: str) -> str:
    parsed = urllib.parse.urlsplit(url)
    query = urllib.parse.parse_qsl(parsed.query, keep_blank_values=True)
    redacted = []
    for key, value in query:
        if key.lower() in {"access_token", "token", "client_secret"}:
            redacted.append((key, "<redacted>"))
        else:
            redacted.append((key, value))
    return urllib.parse.urlunsplit(
        (parsed.scheme, parsed.netloc, parsed.path, urllib.parse.urlencode(redacted), parsed.fragment)
    )


def next_link(header: str) -> str | None:
    if not header:
        return None
    for part in header.split(","):
        sections = part.split(";")
        if len(sections) < 2:
            continue
        url = sections[0].strip()
        rel = ";".join(sections[1:])
        if 'rel="next"' in rel and url.startswith("<") and url.endswith(">"):
            return url[1:-1]
    return None


def run_url() -> str:
    explicit = os.environ.get("GITHUB_RUN_URL", "").strip()
    if explicit:
        return explicit
    server = os.environ.get("GITHUB_SERVER_URL", "https://github.com").rstrip("/")
    repo = os.environ.get("GITHUB_REPOSITORY", "").strip()
    run_id = os.environ.get("GITHUB_RUN_ID", "").strip()
    if repo and run_id:
        return f"{server}/{repo}/actions/runs/{run_id}"
    return ""


def compact(value: Any, limit: int = 160) -> str:
    text = " ".join(str(value or "").split())
    if len(text) <= limit:
        return text
    return text[: max(0, limit - 1)] + "..."


def issue_marker(item: Finding) -> str:
    key = [item.rule_id, item.file, item.evidence or item.line]
    digest = hashlib.sha256(json.dumps(key).encode("utf-8")).hexdigest()
    return f"<!-- harken_quality_finding {digest} -->"


def issue_body(item: Finding, marker: str, run_link: str) -> str:
    location = item.file or "repository"
    if item.line is not None:
        location += f":{item.line}"
    lines = [
        marker,
        "",
        f"- Rule: `{item.rule_id}`",
        f"- Severity: `{item.severity}`",
        f"- Location: `{location}`",
        f"- Commit: `{os.environ.get('GITHUB_SHA', '-')}`",
    ]
    if run_link:
        lines.append(f"- Run: {run_link}")
    lines.extend(["", "## Detail", "", item.detail])
    if item.evidence:
        lines.extend(["", "## Evidence", "", item.evidence])
    lines.extend(["", "## Recommendation", "", item.recommendation])
    return "\n".join(lines)


def sync_issues(client: GitHubClient, findings: list[Finding], run_link: str) -> int:
    if not findings:
        return 0
    existing = {(issue.get("body") or "").partition("\n")[0].strip() for issue in client.list_open_issues()}
    ensured_labels = set()
    created = 0
    for item in findings:
        marker = issue_marker(item)
        if marker in existing:
            continue
        severity = item.severity
        labels = [*ISSUE_LABELS, f"severity/{severity}"]
        for label in labels:
            if label not in ensured_labels:
                client.ensure_label(label)
                ensured_labels.add(label)
        title = f"[Compliance Audit][{SEVERITY_LABELS[severity]}] {compact(item.title, 120)}"
        client.create_issue(title, issue_body(item, marker, run_link), labels)
        existing.add(marker)
        created += 1
    return created


def fit_report(markdown: str, run_link: str, limit: int, *, by_bytes: bool = False) -> str:
    def size(text: str) -> int:
        return len(text.encode("utf-8")) if by_bytes else len(text)

    if size(markdown) <= limit:
        return markdown
    footer = "\n\n> 报告过长，完整报告见本次运行的 `compliance-audit` 附件。\n"
    if run_link:
        footer += f"\n[查看本次巡检详情]({run_link})\n"
    budget = limit - size(footer)
    if by_bytes:
        prefix = markdown.encode("utf-8")[:budget].decode("utf-8", errors="ignore")
    else:
        prefix = markdown[:budget]
    before, closing, _ = prefix.rpartition("</details>")
    if closing:
        return before + closing + footer
    return prefix.partition("\n## ")[0].rstrip() + footer


def comment_pull_request(client: GitHubClient, pr_number: int, body: str) -> None:
    for comment in client.list_comments(pr_number):
        if (comment.get("body") or "").startswith(PR_REPORT_MARKER):
            client.update_comment(comment["id"], body)
            return
    client.create_comment(pr_number, body)


def publish(markdown: str, findings: list[Finding], run_link: str) -> None:
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary_path:
        with Path(summary_path).open("a", encoding="utf-8") as out:
            out.write(fit_report(markdown, run_link, STEP_SUMMARY_BYTES, by_bytes=True))

    event = os.environ.get("GITHUB_EVENT_NAME")
    pr_number = os.environ.get("COMMENT_PR_NUMBER")
    if event == "pull_request":
        if not pr_number:
            return
    elif event not in {"schedule", "workflow_dispatch"} or not findings:
        return

    repo = os.environ.get("GITHUB_REPOSITORY")
    token = os.environ.get("GITHUB_TOKEN")
    if not repo or not token:
        raise PublishError("GITHUB_REPOSITORY and GITHUB_TOKEN are required for GitHub publishing.")
    client = GitHubClient(repo=repo, token=token, api_url=os.environ.get("GITHUB_API_URL", "https://api.github.com"))
    if event == "pull_request":
        marker = f"{PR_REPORT_MARKER}-->\n\n"
        body = marker + fit_report(markdown, run_link, GITHUB_COMMENT_LIMIT - len(marker))
        comment_pull_request(client, int(pr_number), body)
    else:
        created = sync_issues(client, findings, run_link)
        print(f"Created {created} compliance issue(s).")

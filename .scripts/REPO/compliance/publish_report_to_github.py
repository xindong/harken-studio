#!/usr/bin/env python3
"""Publish a compliance audit to the Actions summary, a PR or GitHub Issues."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[3]

PR_REPORT_MARKER = "<!-- harken_quality_pr_report "
GITHUB_COMMENT_LIMIT = 65_536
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


def load_payload(path: Path) -> dict[str, Any]:
    if not path.exists():
        raise PublishError(f"Report JSON does not exist: {path}")
    return json.loads(path.read_text(encoding="utf-8"))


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


def markdown_summary_line(payload: dict[str, Any]) -> str:
    counts = payload["summary"]
    return (
        f"critical {counts['critical']} | high {counts['high']} | "
        f"medium {counts['medium']} | low {counts['low']} | info {counts['info']}"
    )


def compact(value: Any, limit: int = 160) -> str:
    text = " ".join(str(value or "").split())
    if len(text) <= limit:
        return text
    return text[: max(0, limit - 1)] + "..."


def table_value(value: Any) -> str:
    text = str(value if value is not None else "").replace("\r", " ").replace("\n", "<br>")
    return text.replace("|", "\\|") or "-"


def plain_value(value: Any) -> str:
    text = str(value if value is not None else "").strip()
    return text or "-"


def location_text(item: dict[str, Any]) -> str:
    file_path = str(item.get("file") or "").strip()
    if not file_path:
        return "repository"
    if item.get("line") is not None:
        return f"{file_path}:{item.get('line')}"
    return file_path


def issue_marker(item: dict[str, Any]) -> str:
    key = [item["rule_id"], item.get("file"), item.get("evidence") or item.get("line")]
    digest = hashlib.sha256(json.dumps(key).encode("utf-8")).hexdigest()
    return f"<!-- harken_quality_finding {digest} -->"


def issue_body(item: dict[str, Any], marker: str, run_link: str) -> str:
    lines = [
        marker,
        "",
        f"- Rule: `{item['rule_id']}`",
        f"- Severity: `{item['severity']}`",
        f"- Location: `{location_text(item)}`",
        f"- Commit: `{plain_value(os.environ.get('GITHUB_SHA'))}`",
    ]
    if run_link:
        lines.append(f"- Run: {run_link}")
    lines.extend(["", "## Detail", "", item["detail"]])
    if item.get("evidence"):
        lines.extend(["", "## Evidence", "", item["evidence"]])
    lines.extend(["", "## Recommendation", "", item["recommendation"]])
    return "\n".join(lines)


def sync_issues(client: GitHubClient, findings: list[dict[str, Any]], run_link: str) -> int:
    if not findings:
        return 0
    existing = {(issue.get("body") or "").partition("\n")[0].strip() for issue in client.list_open_issues()}
    ensured_labels = set()
    created = 0
    for item in findings:
        marker = issue_marker(item)
        if marker in existing:
            continue
        severity = item["severity"]
        labels = [*ISSUE_LABELS, f"severity/{severity}"]
        for label in labels:
            if label not in ensured_labels:
                client.ensure_label(label)
                ensured_labels.add(label)
        title = f"[Compliance Audit][{SEVERITY_LABELS[severity]}] {compact(item['title'], 120)}"
        client.create_issue(title, issue_body(item, marker, run_link), labels)
        existing.add(marker)
        created += 1
    return created


def summary_markdown(payload: dict[str, Any], run_link: str) -> str:
    lines = [
        "## Compliance Audit",
        "",
        f"- Result: {markdown_summary_line(payload)}",
        f"- Generated at: {payload['generated_at']}",
        f"- Commit: `{plain_value(os.environ.get('GITHUB_SHA'))}`",
    ]
    if run_link:
        lines.append(f"- Run: {run_link}")
    lines.extend(["- Artifact: `compliance-audit`", ""])
    findings = payload["findings"]
    if findings:
        lines.extend(["### All Findings", "", "| Severity | Source | Title | Location |", "| --- | --- | --- | --- |"])
        for item in findings:
            lines.append(
                f"| `{table_value(item['severity'])}` | `{table_value(item['rule_id'])}` | "
                f"{table_value(compact(item['title'], 100))} | `{table_value(location_text(item))}` |"
            )
        lines.append("")
    else:
        lines.extend(["No confirmed findings in this run.", ""])
    return "\n".join(lines)


def append_step_summary(markdown: str) -> None:
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY", "").strip()
    if summary_path:
        with Path(summary_path).open("a", encoding="utf-8") as out:
            print(markdown, file=out)
    else:
        print(markdown)


def pr_comment_body(report_markdown: str, run_link: str) -> str:
    lines = [
        f"{PR_REPORT_MARKER}-->",
        "",
        f"- Commit: `{plain_value(os.environ.get('GITHUB_SHA'))}`",
    ]
    if run_link:
        lines.append(f"- Run: {run_link}")
    lines.extend(["- Artifact: `compliance-audit`", "", report_markdown.strip(), ""])
    rendered = "\n".join(lines)
    if len(rendered) <= GITHUB_COMMENT_LIMIT:
        return rendered

    footer = "\n\n> The report exceeded GitHub's comment size limit and was truncated."
    if run_link:
        footer += f" The complete artifact is available from {run_link}."
    available = GITHUB_COMMENT_LIMIT - len(footer)
    return rendered[:available].rstrip() + footer


def comment_pull_request(client: GitHubClient, pr_number: int, body: str) -> None:
    for comment in client.list_comments(pr_number):
        if (comment.get("body") or "").startswith(PR_REPORT_MARKER):
            client.update_comment(comment["id"], body)
            return
    client.create_comment(pr_number, body)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report-json", required=True)
    parser.add_argument("--report-markdown")
    parser.add_argument("--repo", default=os.environ.get("GITHUB_REPOSITORY", ""))
    parser.add_argument("--token", default=os.environ.get("GITHUB_TOKEN", ""))
    parser.add_argument("--api-url", default=os.environ.get("GITHUB_API_URL", "https://api.github.com"))
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sync-issues", action="store_true")
    mode.add_argument("--comment-pr", type=int)
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args(argv)

    if args.sync_issues and os.environ.get("GITHUB_EVENT_NAME") != "workflow_dispatch":
        parser.error("--sync-issues is only available for workflow_dispatch")
    if args.comment_pr is not None and (args.comment_pr <= 0 or not args.report_markdown):
        parser.error("--comment-pr requires a positive PR number and --report-markdown")

    payload = load_payload(REPO_ROOT / args.report_json)
    link = run_url()
    if not args.sync_issues:
        append_step_summary(summary_markdown(payload, link))
        if args.comment_pr is None:
            return 0
        markdown = (REPO_ROOT / args.report_markdown).read_text(encoding="utf-8")
        body = pr_comment_body(markdown, link)

    if args.dry_run:
        print("Dry run: skipping GitHub writes.")
        return 0
    if not args.repo or not args.token:
        raise PublishError("GITHUB_REPOSITORY and GITHUB_TOKEN are required for GitHub publishing.")
    client = GitHubClient(repo=args.repo, token=args.token, api_url=args.api_url)
    if args.sync_issues:
        created = sync_issues(client, payload["findings"], link)
        append_step_summary(f"Created {created} compliance issue(s).")
    else:
        comment_pull_request(client, args.comment_pr, body)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except PublishError as exc:
        print(f"github publish error: {exc}", file=sys.stderr)
        raise SystemExit(2) from exc

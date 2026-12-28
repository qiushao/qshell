#!/usr/bin/env python3
"""Build QShell user documentation (docs/user + docs/assets) into an offline static HTML site.

Uses only the Python 3 standard library so it works identically on Linux, macOS, and Windows
without installing third-party packages.
"""

from __future__ import annotations

import argparse
import html
import json
import os
import pathlib
import re
import shutil
import sys
from typing import List, Tuple

GITHUB_BLOB_BASE = "https://github.com/qiushao/qshell/blob/master/docs/"

NAV_ITEMS: List[Tuple[str, str, str]] = [
    ("index", "文档首页", "README.md"),
    ("quick-start", "Quick Start 快速上手", "quick-start.md"),
    ("reference/index", "功能参考总览", "reference/README.md"),
    ("reference/sessions-and-workspace", "会话管理与工作区", "reference/sessions-and-workspace.md"),
    ("reference/terminal-and-commands", "终端增强与命令效率", "reference/terminal-and-commands.md"),
    ("reference/files-and-editor", "目录浏览与代码编辑器", "reference/files-and-editor.md"),
    ("reference/git-and-svn", "Git 与 SVN 版本控制", "reference/git-and-svn.md"),
    ("reference/file-transfer", "文件传输（Z/X/YMODEM）", "reference/file-transfer.md"),
    ("reference/x11-forwarding", "SSH X11 图形转发", "reference/x11-forwarding.md"),
    ("reference/lua-scripting", "Lua 自动化脚本参考", "reference/lua-scripting.md"),
    ("reference/mcp", "本地 MCP 控制协议", "reference/mcp.md"),
    ("reference/qsession", "qsession 后台会话保持", "reference/qsession.md"),
]


def md_rel_to_html_rel(md_rel: pathlib.PurePosixPath) -> pathlib.PurePosixPath:
    if md_rel.name.lower() == "readme.md":
        return md_rel.with_name("index.html")
    return md_rel.with_suffix(".html")


def slugify(text: str, used: dict[str, int]) -> str:
    plain = re.sub(r"<[^>]+>", "", text)
    plain = plain.strip().lower()
    slug = re.sub(r"[^\w\u4e00-\u9fff\-]+", "-", plain).strip("-") or "section"
    count = used.get(slug, 0)
    used[slug] = count + 1
    return slug if count == 0 else f"{slug}-{count}"


def rewrite_href(raw_url: str, current_md_rel: pathlib.PurePosixPath, is_image: bool) -> Tuple[str, bool]:
    """Return (rewritten_url, is_external)."""
    url = raw_url.strip()
    if url.startswith(("http://", "https://", "mailto:")):
        return url, True
    if url.startswith("#"):
        return url, False

    path_part, _, frag = url.partition("#")
    current_dir = pathlib.PurePosixPath("user") / current_md_rel.parent
    # Normalize relative POSIX path anchored under docs/
    parts: List[str] = []
    for seg in (current_dir / pathlib.PurePosixPath(path_part)).parts:
        if seg in ("", "."):
            continue
        if seg == "..":
            if parts:
                parts.pop()
        else:
            parts.append(seg)
    norm = pathlib.PurePosixPath(*parts)

    depth_prefix = "../" * (len(current_md_rel.parts) - 1)

    if is_image and len(norm.parts) >= 2 and norm.parts[0] == "assets":
        rel = "/".join(norm.parts)  # assets/xxx.png
        return depth_prefix + rel, False

    if len(norm.parts) >= 2 and norm.parts[0] == "user":
        sub = pathlib.PurePosixPath(*norm.parts[1:])
        if sub.suffix.lower() == ".md":
            html_rel = md_rel_to_html_rel(sub)
            target = depth_prefix + html_rel.as_posix()
            if frag:
                target += "#" + frag
            return target, False
        target = depth_prefix + sub.as_posix()
        if frag:
            target += "#" + frag
        return target, False

    if len(norm.parts) >= 2 and norm.parts[0] == "assets":
        return depth_prefix + norm.as_posix(), False

    # Links pointing outside docs/user (e.g., docs/dev/...) fall back to GitHub
    target = GITHUB_BLOB_BASE + norm.as_posix()
    if frag:
        target += "#" + frag
    return target, True


def render_inline(text: str, current_md_rel: pathlib.PurePosixPath) -> str:
    # Protect inline code spans first
    code_tokens: List[str] = []

    def stash_code(m: re.Match[str]) -> str:
        idx = len(code_tokens)
        code_tokens.append(f"<code>{html.escape(m.group(1))}</code>")
        return f"\x00CODE{idx}\x00"

    text = re.sub(r"`([^`]+)`", stash_code, text)

    # Protect images ![alt](url)
    img_tokens: List[str] = []

    def stash_img(m: re.Match[str]) -> str:
        alt = html.escape(m.group(1), quote=True)
        src, _ = rewrite_href(m.group(2), current_md_rel, is_image=True)
        idx = len(img_tokens)
        img_tokens.append(
            f'<figure class="doc-figure"><img src="{html.escape(src, quote=True)}" '
            f'alt="{alt}" loading="lazy"><figcaption>{alt}</figcaption></figure>'
        )
        return f"\x00IMG{idx}\x00"

    text = re.sub(r"!\[([^\]]*)\]\(([^)]+)\)", stash_img, text)

    # Protect links [label](url)
    link_tokens: List[str] = []

    def stash_link(m: re.Match[str]) -> str:
        label_raw = m.group(1)
        href, is_ext = rewrite_href(m.group(2), current_md_rel, is_image=False)
        # Render emphasis/bold inside link text
        label_html = format_emphasis(html.escape(label_raw))
        label_html = restore_tokens(label_html, code_tokens, "CODE")
        extra = ' target="_blank" rel="noopener noreferrer"' if is_ext else ""
        idx = len(link_tokens)
        link_tokens.append(f'<a href="{html.escape(href, quote=True)}"{extra}>{label_html}</a>')
        return f"\x00LINK{idx}\x00"

    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", stash_link, text)

    escaped = html.escape(text)
    escaped = format_emphasis(escaped)
    escaped = restore_tokens(escaped, link_tokens, "LINK")
    escaped = restore_tokens(escaped, img_tokens, "IMG")
    escaped = restore_tokens(escaped, code_tokens, "CODE")
    return escaped


def format_emphasis(escaped: str) -> str:
    escaped = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", escaped)
    escaped = re.sub(r"(?<!\*)\*([^*]+?)\*(?!\*)", r"<em>\1</em>", escaped)
    return escaped


def restore_tokens(text: str, tokens: List[str], kind: str) -> str:
    for idx, tok in enumerate(tokens):
        text = text.replace(f"\x00{kind}{idx}\x00", tok)
    return text


def split_table_row(line: str) -> List[str]:
    stripped = line.strip()
    if stripped.startswith("|"):
        stripped = stripped[1:]
    if stripped.endswith("|"):
        stripped = stripped[:-1]
    return [cell.strip() for cell in stripped.split("|")]


def is_table_separator(line: str) -> bool:
    stripped = line.strip()
    if "|" not in stripped:
        return False
    cells = split_table_row(stripped)
    return bool(cells) and all(re.fullmatch(r":?-{3,}:?", c) for c in cells)


def render_markdown(
    md_text: str, current_md_rel: pathlib.PurePosixPath
) -> Tuple[str, str, List[Tuple[int, str, str]]]:
    """Convert Markdown text into (html_body, page_title, toc_entries)."""
    lines = md_text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    out: List[str] = []
    toc: List[Tuple[int, str, str]] = []
    used_slugs: dict[str, int] = {}
    page_title = "QShell 使用文档"
    i = 0
    n = len(lines)

    def render_list(start_idx: int, base_indent: int, ordered: bool) -> Tuple[str, int]:
        tag = "ol" if ordered else "ul"
        item_re = re.compile(r"^(\s*)(\d+)\.\s+(.*)$") if ordered else re.compile(r"^(\s*)[-*+]\s+(.*)$")
        parts = [f"<{tag}>"]
        idx = start_idx
        while idx < n:
            line = lines[idx]
            if not line.strip():
                # Peek next non-blank line; continue list only if indented or same-level item
                nxt = idx + 1
                while nxt < n and not lines[nxt].strip():
                    nxt += 1
                if nxt < n:
                    m_next = item_re.match(lines[nxt])
                    if m_next and len(m_next.group(1)) == base_indent:
                        idx = nxt
                        continue
                break

            m = item_re.match(line)
            if not m or len(m.group(1)) != base_indent:
                break

            content_lines = [m.group(3) if ordered else m.group(2)]
            idx += 1
            nested_blocks: List[str] = []

            while idx < n:
                sub = lines[idx]
                if not sub.strip():
                    nxt = idx + 1
                    while nxt < n and not lines[nxt].strip():
                        nxt += 1
                    if nxt < n and len(lines[nxt]) - len(lines[nxt].lstrip(" ")) > base_indent:
                        idx = nxt
                        continue
                    break

                sub_indent = len(sub) - len(sub.lstrip(" "))
                if sub_indent <= base_indent:
                    break

                if re.match(r"^\s*```", sub):
                    fence_indent = sub_indent
                    lang = sub.strip()[3:].strip()
                    idx += 1
                    code_lines: List[str] = []
                    while idx < n and not re.match(r"^\s*```\s*$", lines[idx]):
                        code_lines.append(lines[idx][fence_indent:] if lines[idx].startswith(" " * fence_indent) else lines[idx])
                        idx += 1
                    if idx < n:
                        idx += 1
                    nested_blocks.append(render_code_block(lang, "\n".join(code_lines)))
                elif re.match(r"^\s*[-*+]\s+", sub):
                    sub_html, idx = render_list(idx, sub_indent, ordered=False)
                    nested_blocks.append(sub_html)
                elif re.match(r"^\s*\d+\.\s+", sub):
                    sub_html, idx = render_list(idx, sub_indent, ordered=True)
                    nested_blocks.append(sub_html)
                else:
                    content_lines.append(sub.strip())
                    idx += 1

            item_html = render_inline(" ".join(content_lines), current_md_rel)
            if nested_blocks:
                parts.append(f"<li>{item_html}{''.join(nested_blocks)}</li>")
            else:
                parts.append(f"<li>{item_html}</li>")

        parts.append(f"</{tag}>")
        return "\n".join(parts), idx

    def render_code_block(lang: str, code: str) -> str:
        safe_lang = html.escape(lang or "text")
        safe_code = html.escape(code)
        return (
            f'<div class="code-block">'
            f'<div class="code-header"><span class="code-lang">{safe_lang}</span>'
            f'<button type="button" class="copy-btn" onclick="copyCode(this)">复制</button></div>'
            f'<pre><code class="language-{safe_lang}">{safe_code}</code></pre></div>'
        )

    while i < n:
        line = lines[i]
        stripped = line.strip()

        if not stripped:
            i += 1
            continue

        # Fenced code block
        if stripped.startswith("```"):
            lang = stripped[3:].strip()
            i += 1
            code_lines: List[str] = []
            while i < n and not lines[i].strip().startswith("```"):
                code_lines.append(lines[i])
                i += 1
            if i < n:
                i += 1
            out.append(render_code_block(lang, "\n".join(code_lines)))
            continue

        # Horizontal rule
        if re.fullmatch(r"(-{3,}|\*{3,}|_{3,})", stripped):
            out.append("<hr>")
            i += 1
            continue

        # Headings
        hm = re.match(r"^(#{1,6})\s+(.*)$", line)
        if hm:
            level = len(hm.group(1))
            raw_heading = hm.group(2).strip()
            rendered = render_inline(raw_heading, current_md_rel)
            plain_heading = re.sub(r"<[^>]+>", "", rendered)
            if level == 1 and page_title == "QShell 使用文档":
                page_title = plain_heading
            anchor = slugify(plain_heading, used_slugs)
            if level in (2, 3):
                toc.append((level, anchor, plain_heading))
            out.append(
                f'<h{level} id="{anchor}">{rendered}'
                f'<a class="header-anchor" href="#{anchor}" aria-label="链接到此节">#</a></h{level}>'
            )
            i += 1
            continue

        # Blockquote
        if stripped.startswith(">"):
            quote_lines: List[str] = []
            while i < n and lines[i].strip().startswith(">"):
                q = lines[i].strip()[1:]
                quote_lines.append(q[1:] if q.startswith(" ") else q)
                i += 1
            inner_html, _, _ = render_markdown("\n".join(quote_lines), current_md_rel)
            out.append(f"<blockquote>{inner_html}</blockquote>")
            continue

        # Table
        if "|" in line and i + 1 < n and is_table_separator(lines[i + 1]):
            headers = split_table_row(line)
            i += 2
            rows: List[List[str]] = []
            while i < n and lines[i].strip() and "|" in lines[i]:
                rows.append(split_table_row(lines[i]))
                i += 1
            tparts = ['<div class="table-wrap"><table><thead><tr>']
            for h in headers:
                tparts.append(f"<th>{render_inline(h, current_md_rel)}</th>")
            tparts.append("</tr></thead><tbody>")
            for row in rows:
                tparts.append("<tr>")
                for col_idx in range(len(headers)):
                    cell = row[col_idx] if col_idx < len(row) else ""
                    tparts.append(f"<td>{render_inline(cell, current_md_rel)}</td>")
                tparts.append("</tr>")
            tparts.append("</tbody></table></div>")
            out.append("".join(tparts))
            continue

        # Unordered / ordered lists
        if re.match(r"^\s*[-*+]\s+", line):
            indent = len(line) - len(line.lstrip(" "))
            list_html, i = render_list(i, indent, ordered=False)
            out.append(list_html)
            continue
        if re.match(r"^\s*\d+\.\s+", line):
            indent = len(line) - len(line.lstrip(" "))
            list_html, i = render_list(i, indent, ordered=True)
            out.append(list_html)
            continue

        # Paragraph (accumulate until blank line or block starter)
        para_lines = [stripped]
        i += 1
        while i < n:
            nxt = lines[i]
            nxt_s = nxt.strip()
            if (
                not nxt_s
                or nxt_s.startswith("```")
                or nxt_s.startswith(">")
                or re.match(r"^#{1,6}\s+", nxt)
                or re.fullmatch(r"(-{3,}|\*{3,}|_{3,})", nxt_s)
                or re.match(r"^\s*[-*+]\s+", nxt)
                or re.match(r"^\s*\d+\.\s+", nxt)
                or ("|" in nxt and i + 1 < n and is_table_separator(lines[i + 1]))
            ):
                break
            para_lines.append(nxt_s)
            i += 1

        joined = " ".join(para_lines)
        rendered_para = render_inline(joined, current_md_rel)
        if rendered_para.startswith("<figure ") and rendered_para.endswith("</figure>"):
            out.append(rendered_para)
        else:
            out.append(f"<p>{rendered_para}</p>")

    return "\n".join(out), page_title, toc


CSS_CONTENT = r"""
:root {
  --bg: #ffffff;
  --bg-sidebar: #f6f8fa;
  --bg-surface: #f8fafc;
  --bg-code: #f3f5f8;
  --border: #d8dee6;
  --text: #18202c;
  --text-muted: #576375;
  --accent: #2563eb;
  --accent-soft: #e0ecff;
  --shadow: 0 8px 24px rgba(15, 23, 42, 0.08);
}
@media (prefers-color-scheme: dark) {
  :root:not([data-theme="light"]) {
    --bg: #11151c;
    --bg-sidebar: #161b24;
    --bg-surface: #1b222d;
    --bg-code: #1a212c;
    --border: #2a3342;
    --text: #e8edf5;
    --text-muted: #9aa7ba;
    --accent: #60a5fa;
    --accent-soft: rgba(96, 165, 250, 0.16);
    --shadow: 0 12px 32px rgba(0, 0, 0, 0.45);
  }
}
:root[data-theme="dark"] {
  --bg: #11151c;
  --bg-sidebar: #161b24;
  --bg-surface: #1b222d;
  --bg-code: #1a212c;
  --border: #2a3342;
  --text: #e8edf5;
  --text-muted: #9aa7ba;
  --accent: #60a5fa;
  --accent-soft: rgba(96, 165, 250, 0.16);
  --shadow: 0 12px 32px rgba(0, 0, 0, 0.45);
}
* { box-sizing: border-box; }
html { scroll-behavior: smooth; }
body {
  margin: 0;
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", "Noto Sans CJK SC", "Microsoft YaHei", sans-serif;
  font-size: 15px;
  line-height: 1.75;
  color: var(--text);
  background: var(--bg);
}
.layout {
  display: grid;
  grid-template-columns: 272px minmax(0, 1fr) 230px;
  min-height: 100vh;
}
.sidebar {
  position: sticky;
  top: 0;
  height: 100vh;
  overflow-y: auto;
  background: var(--bg-sidebar);
  border-right: 1px solid var(--border);
  padding: 20px 16px 28px;
}
.brand-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 8px;
  margin-bottom: 14px;
}
.brand {
  font-size: 18px;
  font-weight: 700;
  color: var(--text);
  text-decoration: none;
  display: inline-flex;
  align-items: center;
  gap: 8px;
}
.brand-badge {
  font-size: 11px;
  font-weight: 600;
  padding: 2px 7px;
  border-radius: 999px;
  background: var(--accent-soft);
  color: var(--accent);
}
.theme-btn {
  border: 1px solid var(--border);
  background: var(--bg);
  color: var(--text);
  border-radius: 8px;
  padding: 4px 8px;
  font-size: 12px;
  cursor: pointer;
}
.theme-btn:hover { border-color: var(--accent); }
.search-box {
  width: 100%;
  padding: 8px 10px;
  margin-bottom: 14px;
  border: 1px solid var(--border);
  border-radius: 8px;
  background: var(--bg);
  color: var(--text);
  font-size: 13px;
}
.search-box:focus {
  outline: none;
  border-color: var(--accent);
}
.search-results {
  margin-bottom: 14px;
  border: 1px solid var(--border);
  border-radius: 8px;
  background: var(--bg);
  overflow: hidden;
  display: none;
}
.search-results a {
  display: block;
  padding: 7px 10px;
  text-decoration: none;
  color: var(--text);
  border-bottom: 1px solid var(--border);
  font-size: 13px;
}
.search-results a:last-child { border-bottom: none; }
.search-results a:hover { background: var(--accent-soft); }
.search-results .sr-sub {
  display: block;
  font-size: 11px;
  color: var(--text-muted);
}
.nav-group {
  font-size: 11px;
  font-weight: 700;
  letter-spacing: 0.06em;
  text-transform: uppercase;
  color: var(--text-muted);
  margin: 16px 8px 6px;
}
.nav-link {
  display: block;
  padding: 7px 10px;
  border-radius: 8px;
  color: var(--text);
  text-decoration: none;
  font-size: 14px;
  margin-bottom: 2px;
}
.nav-link:hover { background: var(--accent-soft); }
.nav-link.active {
  background: var(--accent-soft);
  color: var(--accent);
  font-weight: 600;
}
.content {
  max-width: 920px;
  width: 100%;
  margin: 0 auto;
  padding: 34px 44px 72px;
}
.toc {
  position: sticky;
  top: 0;
  height: 100vh;
  overflow-y: auto;
  padding: 34px 18px 28px 8px;
  border-left: 1px solid var(--border);
  font-size: 13px;
}
.toc-title {
  font-size: 12px;
  font-weight: 700;
  color: var(--text-muted);
  margin-bottom: 10px;
}
.toc a {
  display: block;
  padding: 3px 0;
  color: var(--text-muted);
  text-decoration: none;
  line-height: 1.45;
}
.toc a:hover { color: var(--accent); }
.toc a.lvl-3 { padding-left: 12px; font-size: 12px; }
h1, h2, h3, h4 {
  color: var(--text);
  line-height: 1.35;
  scroll-margin-top: 20px;
}
h1 { font-size: 30px; margin-top: 0; padding-bottom: 10px; border-bottom: 1px solid var(--border); }
h2 { font-size: 22px; margin-top: 34px; padding-bottom: 6px; border-bottom: 1px solid var(--border); }
h3 { font-size: 17px; margin-top: 24px; }
.header-anchor {
  margin-left: 8px;
  color: var(--text-muted);
  text-decoration: none;
  opacity: 0;
  font-weight: 400;
}
h1:hover .header-anchor, h2:hover .header-anchor, h3:hover .header-anchor { opacity: 0.7; }
a { color: var(--accent); }
hr { border: none; border-top: 1px solid var(--border); margin: 28px 0; }
blockquote {
  margin: 16px 0;
  padding: 10px 16px;
  border-left: 4px solid var(--accent);
  background: var(--bg-surface);
  border-radius: 0 8px 8px 0;
  color: var(--text-muted);
}
blockquote p { margin: 4px 0; }
code {
  font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, "DejaVu Sans Mono", monospace;
  font-size: 0.9em;
  background: var(--bg-code);
  padding: 2px 5px;
  border-radius: 5px;
}
.code-block {
  margin: 16px 0;
  border: 1px solid var(--border);
  border-radius: 10px;
  overflow: hidden;
  background: var(--bg-code);
}
.code-header {
  display: flex;
  justify-content: space-between;
  align-items: center;
  padding: 6px 12px;
  border-bottom: 1px solid var(--border);
  font-size: 12px;
  color: var(--text-muted);
}
.copy-btn {
  border: 1px solid var(--border);
  background: var(--bg);
  color: var(--text);
  border-radius: 6px;
  padding: 2px 8px;
  font-size: 12px;
  cursor: pointer;
}
.copy-btn:hover { border-color: var(--accent); color: var(--accent); }
.code-block pre {
  margin: 0;
  padding: 14px 16px;
  overflow-x: auto;
  line-height: 1.55;
}
.code-block pre code {
  background: transparent;
  padding: 0;
  font-size: 13px;
}
.table-wrap { overflow-x: auto; margin: 16px 0; }
table {
  width: 100%;
  border-collapse: collapse;
  font-size: 14px;
}
th, td {
  border: 1px solid var(--border);
  padding: 8px 12px;
  text-align: left;
  vertical-align: top;
}
th { background: var(--bg-surface); font-weight: 600; }
ul, ol { padding-left: 24px; }
li { margin: 5px 0; }
.doc-figure {
  margin: 20px 0;
  text-align: center;
}
.doc-figure img {
  max-width: 100%;
  height: auto;
  border-radius: 10px;
  border: 1px solid var(--border);
  box-shadow: var(--shadow);
  cursor: zoom-in;
}
.doc-figure figcaption {
  margin-top: 8px;
  font-size: 12px;
  color: var(--text-muted);
}
.pager {
  display: flex;
  justify-content: space-between;
  gap: 16px;
  margin-top: 44px;
  padding-top: 20px;
  border-top: 1px solid var(--border);
}
.pager a {
  display: inline-block;
  padding: 10px 14px;
  border: 1px solid var(--border);
  border-radius: 10px;
  text-decoration: none;
  color: var(--text);
  font-size: 14px;
}
.pager a:hover { border-color: var(--accent); color: var(--accent); }
.lightbox {
  position: fixed;
  inset: 0;
  background: rgba(0, 0, 0, 0.82);
  display: none;
  align-items: center;
  justify-content: center;
  padding: 24px;
  z-index: 9999;
  cursor: zoom-out;
}
.lightbox.open { display: flex; }
.lightbox img {
  max-width: 96vw;
  max-height: 94vh;
  border-radius: 8px;
  box-shadow: 0 20px 60px rgba(0, 0, 0, 0.6);
}
@media (max-width: 1180px) {
  .layout { grid-template-columns: 250px minmax(0, 1fr); }
  .toc { display: none; }
}
@media (max-width: 820px) {
  .layout { grid-template-columns: 1fr; }
  .sidebar { position: static; height: auto; border-right: none; border-bottom: 1px solid var(--border); }
  .content { padding: 24px 18px 56px; }
}
"""


JS_TEMPLATE = r"""
(function () {
  var saved = localStorage.getItem('qshell-docs-theme');
  if (saved === 'light' || saved === 'dark') {
    document.documentElement.setAttribute('data-theme', saved);
  }
})();

function toggleTheme() {
  var root = document.documentElement;
  var cur = root.getAttribute('data-theme');
  var isDark = cur === 'dark' || (!cur && window.matchMedia('(prefers-color-scheme: dark)').matches);
  var next = isDark ? 'light' : 'dark';
  root.setAttribute('data-theme', next);
  localStorage.setItem('qshell-docs-theme', next);
}

function copyCode(btn) {
  var pre = btn.closest('.code-block').querySelector('pre code');
  if (!pre) return;
  var text = pre.innerText;
  if (navigator.clipboard && navigator.clipboard.writeText) {
    navigator.clipboard.writeText(text).then(function () {
      btn.textContent = '已复制';
      setTimeout(function () { btn.textContent = '复制'; }, 1500);
    });
  } else {
    var ta = document.createElement('textarea');
    ta.value = text;
    document.body.appendChild(ta);
    ta.select();
    document.execCommand('copy');
    document.body.removeChild(ta);
    btn.textContent = '已复制';
    setTimeout(function () { btn.textContent = '复制'; }, 1500);
  }
}

document.addEventListener('DOMContentLoaded', function () {
  var lb = document.getElementById('lightbox');
  var lbImg = document.getElementById('lightbox-img');
  document.querySelectorAll('.doc-figure img').forEach(function (img) {
    img.addEventListener('click', function () {
      lbImg.src = img.src;
      lbImg.alt = img.alt;
      lb.classList.add('open');
    });
  });
  lb.addEventListener('click', function () { lb.classList.remove('open'); });
  document.addEventListener('keydown', function (e) {
    if (e.key === 'Escape') lb.classList.remove('open');
  });

  var input = document.getElementById('doc-search');
  var box = document.getElementById('search-results');
  var index = window.QSHELL_SEARCH_INDEX || [];
  var prefix = document.body.getAttribute('data-root') || '';
  if (!input || !box) return;
  input.addEventListener('input', function () {
    var q = input.value.trim().toLowerCase();
    if (!q) {
      box.style.display = 'none';
      box.innerHTML = '';
      return;
    }
    var hits = [];
    for (var i = 0; i < index.length && hits.length < 12; i++) {
      var item = index[i];
      if (item.title.toLowerCase().indexOf(q) !== -1 || item.section.toLowerCase().indexOf(q) !== -1) {
        hits.push(item);
      }
    }
    if (!hits.length) {
      box.innerHTML = '<a href="javascript:void(0)">未找到匹配章节</a>';
    } else {
      box.innerHTML = hits.map(function (h) {
        var href = prefix + h.href;
        return '<a href="' + href + '">' + h.section + '<span class="sr-sub">' + h.title + '</span></a>';
      }).join('');
    }
    box.style.display = 'block';
  });
});
"""


def build_site(docs_root: pathlib.Path, out_dir: pathlib.Path, version: str) -> None:
    user_dir = docs_root / "user"
    assets_dir = docs_root / "assets"
    if not user_dir.is_dir():
        raise FileNotFoundError(f"User docs directory not found: {user_dir}")

    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Copy image assets
    if assets_dir.is_dir():
        shutil.copytree(assets_dir, out_dir / "assets")

    # Collect ordered pages (NAV_ITEMS first, then any extra .md files)
    ordered_mds: List[Tuple[str, pathlib.PurePosixPath]] = []
    seen: set[pathlib.PurePosixPath] = set()
    for _, label, rel_str in NAV_ITEMS:
        rel = pathlib.PurePosixPath(rel_str)
        if (user_dir / rel).is_file():
            ordered_mds.append((label, rel))
            seen.add(rel)

    for md_path in sorted(user_dir.rglob("*.md")):
        rel = pathlib.PurePosixPath(md_path.relative_to(user_dir).as_posix())
        if rel not in seen:
            ordered_mds.append((rel.stem, rel))
            seen.add(rel)

    # Pass 1: render markdown & build search index
    rendered_pages = []
    search_index = []
    for nav_label, md_rel in ordered_mds:
        md_text = (user_dir / md_rel).read_text(encoding="utf-8")
        body_html, page_title, toc = render_markdown(md_text, md_rel)
        html_rel = md_rel_to_html_rel(md_rel)
        rendered_pages.append((nav_label, md_rel, html_rel, page_title, body_html, toc))
        search_index.append({"title": page_title, "section": nav_label, "href": html_rel.as_posix()})
        for _, anchor, heading in toc:
            search_index.append({
                "title": page_title,
                "section": heading,
                "href": f"{html_rel.as_posix()}#{anchor}",
            })

    (out_dir / "style.css").write_text(CSS_CONTENT.strip() + "\n", encoding="utf-8")
    search_js = (
        f"window.QSHELL_SEARCH_INDEX = {json.dumps(search_index, ensure_ascii=False)};\n"
        + JS_TEMPLATE.strip()
        + "\n"
    )
    (out_dir / "docs.js").write_text(search_js, encoding="utf-8")

    # Pass 2: write full HTML pages
    for idx, (nav_label, md_rel, html_rel, page_title, body_html, toc) in enumerate(rendered_pages):
        depth_prefix = "../" * (len(html_rel.parts) - 1)

        # Build sidebar nav HTML
        nav_parts = ['<div class="nav-group">入门</div>']
        ref_started = False
        for item_label, _, item_html_rel, _, _, _ in rendered_pages:
            if not ref_started and item_html_rel.parts[0] == "reference":
                nav_parts.append('<div class="nav-group">功能参考（Reference）</div>')
                ref_started = True
            active_cls = " active" if item_html_rel == html_rel else ""
            href = depth_prefix + item_html_rel.as_posix()
            nav_parts.append(
                f'<a class="nav-link{active_cls}" href="{html.escape(href, quote=True)}">'
                f"{html.escape(item_label)}</a>"
            )

        # Build TOC HTML
        if toc:
            toc_links = [
                f'<a class="lvl-{lvl}" href="#{anchor}">{html.escape(title)}</a>'
                for lvl, anchor, title in toc
            ]
            toc_html = '<aside class="toc"><div class="toc-title">本页目录</div>' + "".join(toc_links) + "</aside>"
        else:
            toc_html = '<aside class="toc"></aside>'

        # Prev / Next pager
        prev_html = "<span></span>"
        if idx > 0:
            prev_label, _, prev_rel, _, _, _ = rendered_pages[idx - 1]
            prev_html = (
                f'<a href="{html.escape(depth_prefix + prev_rel.as_posix(), quote=True)}">'
                f"← {html.escape(prev_label)}</a>"
            )
        next_html = "<span></span>"
        if idx + 1 < len(rendered_pages):
            next_label, _, next_rel, _, _, _ = rendered_pages[idx + 1]
            next_html = (
                f'<a href="{html.escape(depth_prefix + next_rel.as_posix(), quote=True)}">'
                f"{html.escape(next_label)} →</a>"
            )

        version_badge = f"v{html.escape(version)}" if version else "Docs"
        full_html = f"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>{html.escape(page_title)} - QShell 使用文档</title>
  <link rel="stylesheet" href="{depth_prefix}style.css">
</head>
<body data-root="{depth_prefix}">
  <div class="layout">
    <nav class="sidebar">
      <div class="brand-row">
        <a class="brand" href="{depth_prefix}index.html">QShell <span class="brand-badge">{version_badge}</span></a>
        <button type="button" class="theme-btn" onclick="toggleTheme()" title="切换浅色/深色主题">主题</button>
      </div>
      <input id="doc-search" class="search-box" type="search" placeholder="搜索文档章节…" autocomplete="off">
      <div id="search-results" class="search-results"></div>
      {"".join(nav_parts)}
    </nav>
    <main class="content">
      {body_html}
      <div class="pager">{prev_html}{next_html}</div>
    </main>
    {toc_html}
  </div>
  <div id="lightbox" class="lightbox"><img id="lightbox-img" alt=""></div>
  <script src="{depth_prefix}docs.js"></script>
</body>
</html>
"""
        dest = out_dir / html_rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(full_html, encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Build QShell static HTML user documentation.")
    parser.add_argument("--docs-root", required=True, help="Path to repository docs/ directory.")
    parser.add_argument("--output-dir", required=True, help="Output directory for generated HTML site.")
    parser.add_argument("--version", default="", help="Application version displayed in docs header.")
    args = parser.parse_args()

    build_site(pathlib.Path(args.docs_root), pathlib.Path(args.output_dir), args.version)
    return 0


if __name__ == "__main__":
    sys.exit(main())

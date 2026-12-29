#!/usr/bin/env python3
"""Minifilesharing: a tiny web server that lists files in a folder and
allows uploading new files to it.

Usage:
    python server.py [FOLDER] [--port PORT] [--host HOST]

FOLDER is the folder to list and upload into (default: current directory).
Uses only the Python standard library - no dependencies (Python 3.9+).
"""

import argparse
import html
import os
import sys
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, quote, unquote, urlparse

# Folder the server lists / uploads into (set in main()).
SHARE_DIR = os.getcwd()


def format_size(num_bytes):
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if num_bytes < 1024 or unit == "TB":
            if unit == "B":
                return f"{num_bytes} {unit}"
            return f"{num_bytes:.1f} {unit}"
        num_bytes /= 1024.0
    return f"{num_bytes} B"


PAGE_TEMPLATE = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>File sharing: {folder}</title>
<style>
  body {{ font-family: system-ui, sans-serif; margin: 2rem auto; max-width: 60rem;
         padding: 0 1rem; color: #222; background: #fafafa; }}
  h1 {{ font-size: 1.4rem; }}
  table {{ width: 100%; border-collapse: collapse; background: #fff;
           box-shadow: 0 1px 3px rgba(0,0,0,.1); }}
  th, td {{ text-align: left; padding: .5rem .75rem; border-bottom: 1px solid #eee; }}
  th {{ background: #f0f0f0; }}
  tr:hover td {{ background: #f7fbff; }}
  .flash {{ padding: .75rem 1rem; border-radius: 6px; margin: 1rem 0; }}
  .ok {{ background: #e6f7e6; border: 1px solid #9cda9c; }}
  .err {{ background: #fdecea; border: 1px solid #f2a9a1; }}
  .upload {{ background: #fff; padding: 1rem; margin: 1rem 0;
             box-shadow: 0 1px 3px rgba(0,0,0,.1); }}
  input[type=file] {{ margin-right: .5rem; }}
  button {{ padding: .4rem 1rem; cursor: pointer; }}
  a {{ color: #06c; }}
</style>
</head>
<body>
<h1>Files in <code>{folder}</code></h1>
{flash}
<div class="upload">
  <form method="POST" action="{upload_action}" enctype="multipart/form-data">
    <input type="file" name="files" multiple>
    <button type="submit">Upload</button>
    <span style="color:#666">(multiple files allowed)</span>
  </form>
</div>
<table>
<thead><tr><th>Name</th><th>Size</th><th>Modified</th><th>Download</th></tr></thead>
<tbody>
{rows}
</tbody>
</table>
<p style="color:#666;font-size:.85rem">Share folder: {folder}</p>
</body>
</html>
"""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    # ---- helpers ----------------------------------------------------

    def send_html(self, body, status=200):
        data = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def safe_join(self, relpath):
        """Resolve a path under SHARE_DIR, refusing traversal."""
        relpath = unquote(relpath).lstrip("/\\")
        target = os.path.realpath(os.path.join(SHARE_DIR, relpath))
        root = os.path.realpath(SHARE_DIR)
        if target != root and not target.startswith(root + os.sep):
            return None
        return target

    # ---- GET: listing & downloads ------------------------------------

    def do_GET(self):
        parsed = urlparse(self.path)

        if parsed.path == "/":
            qs = parse_qs(parsed.query)
            self.serve_listing(qs.get("path", [""])[0])
        elif parsed.path == "/download":
            qs = parse_qs(parsed.query)
            name = qs.get("f", [""])[0]
            path = self.safe_join(name)
            if path is None or not os.path.isfile(path):
                self.send_html("<h1>404 Not Found</h1>", status=404)
                return
            self.serve_download(path)
        else:
            self.send_html("<h1>404 Not Found</h1>", status=404)

    def serve_listing(self, relpath, flash=""):
        root = self.safe_join(relpath)
        if root is None or not os.path.isdir(root):
            self.send_html("<h1>404 Not Found</h1>", status=404)
            return

        rows = []
        relpath = relpath.strip("/\\")
        if relpath:
            parent = relpath.rsplit("/", 1)[0] if "/" in relpath else ""
            rows.append(
                '<tr><td colspan="4"><a href="/?path=%s">..</a></td></tr>'
                % quote(parent)
            )
        try:
            entries = sorted(
                os.scandir(root),
                key=lambda e: (not e.is_dir(), e.name.lower()),
            )
        except PermissionError:
            self.send_html("<h1>Permission denied</h1>", status=403)
            return

        for entry in entries:
            rel = os.path.join(relpath, entry.name) if relpath else entry.name
            href = "/?path=" + quote(rel)
            if entry.is_dir():
                name_html = '<a href="%s">%s/</a>' % (href, html.escape(entry.name))
                size = "-"
                mtime = "-"
                download_html = ""
            else:
                name_html = html.escape(entry.name)
                try:
                    st = entry.stat()
                    size = format_size(st.st_size)
                    mtime = datetime.fromtimestamp(st.st_mtime).strftime(
                        "%Y-%m-%d %H:%M"
                    )
                except OSError:
                    size = "?"
                    mtime = "?"
                download_html = '<a href="/download?f=%s">download</a>' % quote(rel)
            rows.append(
                "<tr><td>%s</td><td>%s</td><td>%s</td><td>%s</td></tr>"
                % (name_html, size, mtime, download_html)
            )

        upload_action = "/upload" if not relpath else "/upload?path=" + quote(relpath)
        body = PAGE_TEMPLATE.format(
            folder=html.escape(SHARE_DIR),
            flash=flash,
            upload_action=upload_action,
            rows="\n".join(rows) or '<tr><td colspan="4"><em>empty</em></td></tr>',
        )
        self.send_html(body)

    def serve_download(self, path):
        size = os.path.getsize(path)
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size))
        self.send_header(
            "Content-Disposition",
            'attachment; filename="%s"' % os.path.basename(path).replace('"', "_"),
        )
        self.end_headers()
        try:
            with open(path, "rb") as f:
                while True:
                    chunk = f.read(64 * 1024)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
        except (BrokenPipeError, ConnectionResetError):
            pass  # client cancelled

    # ---- POST: uploads ------------------------------------------------

    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path != "/upload":
            self.send_html("<h1>404 Not Found</h1>", status=404)
            return

        content_type = self.headers.get("Content-Type", "")
        if "multipart/form-data" not in content_type:
            self.send_html("<h1>Expected multipart upload</h1>", status=400)
            return

        length = int(self.headers.get("Content-Length", 0))
        try:
            files = self.read_multipart(length)
        except Exception as exc:
            self.send_html(
                "<h1>Bad upload: %s</h1>" % html.escape(str(exc)), status=400
            )
            return

        # Which subfolder to upload into (optional, via ?path=...).
        qs = parse_qs(parsed.query)
        relpath = qs.get("path", [""])[0].strip("/\\")

        dest_dir = self.safe_join(relpath)
        if dest_dir is None:
            self.send_html("<h1>Invalid upload path</h1>", status=400)
            return
        os.makedirs(dest_dir, exist_ok=True)

        saved, skipped = [], []
        for filename, data in files:
            filename = os.path.basename(filename)
            if not filename:
                continue
            dest = unique_path(os.path.join(dest_dir, filename))
            try:
                with open(dest, "wb") as out:
                    out.write(data)
                saved.append(os.path.basename(dest))
            except OSError as exc:
                skipped.append("%s (%s)" % (filename, exc))

        if saved:
            msg = '<div class="flash ok">Saved: %s</div>' % (
                ", ".join(html.escape(s) for s in saved)
            )
        else:
            msg = '<div class="flash err">No files were saved.</div>'
        if skipped:
            msg += '<div class="flash err">Skipped: %s</div>' % (
                ", ".join(html.escape(s) for s in skipped)
            )

        self.serve_listing(relpath, flash=msg)

    def read_multipart(self, length):
        """Parse a multipart/form-data body; return [(filename, bytes)]."""
        boundary = None
        for part in self.headers.get("Content-Type", "").split(";"):
            part = part.strip()
            if part.startswith("boundary="):
                boundary = part[len("boundary="):].strip('"')
        if not boundary:
            raise ValueError("no boundary in Content-Type")

        body = self.rfile.read(length)
        delim = ("--" + boundary).encode("latin-1")
        files = []
        for chunk in body.split(delim):
            if not chunk or chunk.startswith(b"--"):
                continue
            chunk = chunk.removeprefix(b"\r\n").removesuffix(b"\r\n")
            header_blob, sep, data = chunk.partition(b"\r\n\r\n")
            if not sep:
                continue
            headers = header_blob.decode("latin-1", "replace")
            filename = None
            for line in headers.splitlines():
                if line.lower().startswith("content-disposition:"):
                    for param in line.split(";")[1:]:
                        param = param.strip()
                        if param.lower().startswith("filename="):
                            filename = param[len("filename="):].strip('"')
            if filename:
                files.append((filename, data))
        return files

    def log_message(self, fmt, *args):
        sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))


def unique_path(path):
    """Return a path that does not yet exist (appends ' (n)' if needed)."""
    if not os.path.exists(path):
        return path
    base, ext = os.path.splitext(path)
    for i in range(1, 10000):
        candidate = "%s (%d)%s" % (base, i, ext)
        if not os.path.exists(candidate):
            return candidate
    return path


def main():
    global SHARE_DIR

    parser = argparse.ArgumentParser(
        description="Serve a folder over HTTP with browsing and uploads."
    )
    parser.add_argument(
        "folder",
        nargs="?",
        default=".",
        help="Folder to list and upload into (default: current directory)",
    )
    parser.add_argument(
        "--port", "-p", type=int, default=8000, help="Port to listen on (default: 8000)"
    )
    parser.add_argument(
        "--host",
        "-H",
        default="0.0.0.0",
        help="Address to bind (default: 0.0.0.0, i.e. all "
        "interfaces; use 127.0.0.1 for local-only)",
    )
    args = parser.parse_args()

    folder = os.path.abspath(args.folder)
    if not os.path.isdir(folder):
        os.makedirs(folder, exist_ok=True)
    SHARE_DIR = folder

    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print("Serving %s" % folder)
    print(
        "Open http://%s:%d/ in a browser (Ctrl+C to stop)"
        % (args.host if args.host != "0.0.0.0" else "localhost", args.port)
    )
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")


if __name__ == "__main__":
    main()
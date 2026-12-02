"""Read-only web access for Cissia: search the web and read public pages as plain text."""

from html.parser import HTMLParser
import ipaddress
import json
import os
from pathlib import Path
import re
import socket
import urllib.error
import urllib.parse
import urllib.request

USER_AGENT = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
              "(KHTML, like Gecko) Chrome/124.0 Safari/537.36")
DOWNLOAD_LIMIT = 3 * 1024 * 1024
PAGE_CHUNK = 12000
TIMEOUT = 20
TEXT_TYPES = ("text/html", "application/xhtml+xml", "text/plain", "application/json", "text/xml",
              "application/xml", "text/markdown", "application/rss+xml", "application/atom+xml")
SKIP_TAGS = {"script", "style", "noscript", "svg", "template", "iframe", "head", "nav", "footer", "form"}
BLOCK_TAGS = {"p", "div", "br", "li", "ul", "ol", "tr", "table", "section", "article", "header", "main",
              "h1", "h2", "h3", "h4", "h5", "h6", "pre", "blockquote", "dd", "dt", "figcaption"}


def public_host(host):
    """Reject hosts that resolve to this machine or the local network."""
    if not host:
        return False
    try:
        addresses = {info[4][0] for info in socket.getaddrinfo(host, None)}
    except socket.gaierror:
        raise ValueError(f"Could not resolve {host}")
    for address in addresses:
        ip = ipaddress.ip_address(address.split("%")[0])
        if (ip.is_private or ip.is_loopback or ip.is_link_local or ip.is_reserved
                or ip.is_multicast or ip.is_unspecified):
            return False
    return bool(addresses)


def check_url(url):
    if not isinstance(url, str) or len(url) > 2048:
        raise ValueError("Supply an http or https URL up to 2,048 characters")
    parts = urllib.parse.urlsplit(url.strip())
    if parts.scheme not in ("http", "https") or not parts.hostname:
        raise ValueError("Only public http and https URLs can be opened")
    if parts.username or parts.password:
        raise ValueError("URLs with embedded credentials are not allowed")
    if not public_host(parts.hostname):
        raise ValueError("Local and private network addresses are blocked")
    return parts.geturl()


class CheckedRedirects(urllib.request.HTTPRedirectHandler):
    max_redirections = 5

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        check_url(newurl)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


OPENER = urllib.request.build_opener(CheckedRedirects)


def download(url, headers=None, data=None):
    request = urllib.request.Request(check_url(url), data=data, headers={
        "User-Agent": USER_AGENT, "Accept-Language": "en-US,en;q=0.9", **(headers or {})})
    try:
        with OPENER.open(request, timeout=TIMEOUT) as response:
            body = response.read(DOWNLOAD_LIMIT + 1)
            return response.geturl(), response.status, response.headers, body[:DOWNLOAD_LIMIT], len(body) > DOWNLOAD_LIMIT
    except urllib.error.HTTPError as error:
        raise ValueError(f"The site answered HTTP {error.code}") from None
    except (urllib.error.URLError, TimeoutError, socket.timeout) as error:
        reason = getattr(error, "reason", error)
        raise ValueError(f"Could not reach the site: {reason}") from None


class PageText(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.parts = []
        self.skip = 0
        self.title = ""
        self.in_title = False

    def handle_starttag(self, tag, attrs):
        if tag in SKIP_TAGS:
            self.skip += 1
        elif tag == "title":
            self.in_title = True
        if tag in BLOCK_TAGS:
            self.parts.append("\n")

    def handle_endtag(self, tag):
        if tag in SKIP_TAGS and self.skip:
            self.skip -= 1
        elif tag == "title":
            self.in_title = False
        if tag in BLOCK_TAGS:
            self.parts.append("\n")

    def handle_data(self, data):
        if self.in_title:
            self.title += data
        elif not self.skip:
            self.parts.append(data)

    def text(self):
        lines = (" ".join(line.split()) for line in "".join(self.parts).splitlines())
        return re.sub(r"\n{3,}", "\n\n", "\n".join(lines)).strip()


def decode_body(headers, body):
    charset = headers.get_content_charset() or "utf-8"
    try:
        return body.decode(charset, errors="replace")
    except LookupError:
        return body.decode("utf-8", errors="replace")


WIKI_AGENT = "compAInion/1.0 (local desktop assistant)"
EXA_ENDPOINT = "https://mcp.exa.ai/mcp"


def mcp_result(text):
    """Find the JSON-RPC answer in a plain JSON or server-sent-events MCP response."""
    payloads = [text.strip()] + [line[6:] for line in text.splitlines() if line.startswith("data: ")]
    for payload in payloads:
        if not payload.startswith("{"):
            continue
        try:
            message = json.loads(payload)
        except ValueError:
            continue
        if not isinstance(message, dict) or "id" not in message or "method" in message:
            continue
        if isinstance(message.get("error"), dict):
            raise ValueError(str(message["error"].get("message") or "Search request failed"))
        if isinstance(message.get("result"), dict):
            return message["result"]
    raise ValueError("The search service returned an unreadable response")


def exa_results(text):
    """Parse Exa's text blocks (Title/URL/Published/Highlights), as OpenCode does."""
    results = []
    for block in re.split(r"\n\n---\n\n", text):
        url = re.search(r"^URL:\s*(.+)$", block, re.M)
        if not url:
            continue
        title = re.search(r"^Title:\s*(.+)$", block, re.M)
        published = re.search(r"^Published:\s*(.+)$", block, re.M)
        content = re.search(r"^(?:Highlights|Text):\s*\n?([\s\S]*)$", block, re.M)
        result = {"title": title[1].strip() if title and title[1].strip() != "N/A" else "",
                  "url": url[1].strip(), "snippet": content[1].strip() if content else ""}
        if published and published[1].strip() != "N/A":
            result["published"] = published[1].strip()
        results.append(result)
    return results


class WebTools:
    """Search like OpenCode: Exa's hosted MCP needs no key; Tavily or Brave are used when a key is set."""

    def __init__(self, key_directory=None):
        self.key_directory = Path(key_directory) if key_directory else None

    def key(self, variable, filename):
        value = os.environ.get(variable, "").strip()
        if not value and self.key_directory:
            path = self.key_directory / filename
            if path.is_file():
                value = path.read_text(encoding="utf-8-sig").strip()
        return value

    def provider(self):
        if self.key("TAVILY_API_KEY", "tavily.key"):
            return "Tavily"
        if self.key("BRAVE_SEARCH_API_KEY", "brave.key"):
            return "Brave Search"
        return "Exa"

    def exa(self, query, count):
        # The same keyless endpoint OpenCode uses. An optional key raises the free quota.
        url = EXA_ENDPOINT
        key = self.key("EXA_API_KEY", "exa.key")
        if key:
            url += "?" + urllib.parse.urlencode({"exaApiKey": key})
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {
            "name": "web_search_exa", "arguments": {"query": query, "numResults": count}}}).encode("utf-8")
        _, _, headers, raw, _ = download(url, data=body, headers={
            "Content-Type": "application/json", "Accept": "application/json, text/event-stream"})
        result = mcp_result(decode_body(headers, raw))
        text = "\n".join(item.get("text", "") for item in result.get("content") or []
                         if isinstance(item, dict))
        if result.get("isError"):
            raise ValueError(f"Exa search failed: {text[:300] or 'unknown error'}")
        return exa_results(text), None

    def tavily(self, query, count):
        body = json.dumps({"query": query, "max_results": count, "search_depth": "basic",
                           "include_answer": True}).encode("utf-8")
        _, _, _, raw, _ = download("https://api.tavily.com/search", data=body, headers={
            "Content-Type": "application/json",
            "Authorization": "Bearer " + self.key("TAVILY_API_KEY", "tavily.key")})
        data = json.loads(raw)
        results = [{"title": item.get("title") or "", "url": item.get("url") or "",
                    "snippet": item.get("content") or ""} for item in data.get("results", [])]
        return results, data.get("answer")

    def brave(self, query, count):
        _, _, _, raw, _ = download(
            "https://api.search.brave.com/res/v1/web/search?" + urllib.parse.urlencode(
                {"q": query, "count": count, "text_decorations": 0}),
            headers={"Accept": "application/json",
                     "X-Subscription-Token": self.key("BRAVE_SEARCH_API_KEY", "brave.key")})
        data = json.loads(raw)
        return [{"title": item.get("title") or "", "url": item.get("url") or "",
                 "snippet": re.sub(r"<[^>]+>", "", item.get("description") or "")}
                for item in (data.get("web") or {}).get("results", [])], None

    def wikipedia(self, query, count):
        _, _, _, raw, _ = download("https://en.wikipedia.org/w/api.php?" + urllib.parse.urlencode(
            {"action": "query", "list": "search", "srsearch": query, "srlimit": count,
             "format": "json", "utf8": 1}), headers={"User-Agent": WIKI_AGENT})
        return [{"title": item["title"],
                 "url": "https://en.wikipedia.org/wiki/" + urllib.parse.quote(item["title"].replace(" ", "_")),
                 "snippet": re.sub(r"<[^>]+>", "", item.get("snippet") or "")}
                for item in json.loads(raw).get("query", {}).get("search", [])], None

    def web_search(self, _confirm, _cancel, query, count=5):
        if not isinstance(query, str) or not query.strip() or len(query) > 400:
            raise ValueError("Supply a search query up to 400 characters")
        if type(count) is not int or not 1 <= count <= 10:
            raise ValueError("Request between 1 and 10 results")
        source = self.provider()
        search = {"Tavily": self.tavily, "Brave Search": self.brave, "Exa": self.exa}[source]
        fallback_reason = None
        try:
            results, answer = search(query.strip(), count)
        except ValueError as error:
            if source != "Exa":
                raise
            # Keyless Exa can run out of quota; Wikipedia still answers general questions.
            fallback_reason = str(error)
            source = "Wikipedia"
            results, answer = self.wikipedia(query.strip(), count)
        seen = set()
        unique = []
        for result in results:
            if result["url"].startswith(("http://", "https://")) and result["url"] not in seen:
                seen.add(result["url"])
                snippet = result.pop("snippet", "")
                item = {key: " ".join(value.split())[:300] for key, value in result.items()}
                # Exa returns page highlights (often tables); keep their line breaks, bounded per result.
                item["snippet"] = re.sub(r"\n{3,}", "\n\n", snippet.strip())[:1500]
                unique.append(item)
        reply = {"query": query, "source": source, "results": unique[:count]}
        if answer:
            reply["answer"] = " ".join(str(answer).split())[:1500]
        if source == "Wikipedia":
            reply["note"] = (f"Web search was unavailable ({fallback_reason}), so only Wikipedia was searched. "
                             "It does not cover news, prices, or recent events; say so if that limits the answer.")
        elif not unique:
            reply["note"] = "No results were found. Try a shorter or different query."
        else:
            reply["note"] = "Snippets can be outdated or wrong. Open a page with fetch_url to confirm details."
        return reply

    def fetch_url(self, _confirm, _cancel, url, offset=0):
        if type(offset) is not int or offset < 0:
            raise ValueError("Offset must be a nonnegative integer")
        final_url, status, headers, body, truncated = download(url)
        content_type = headers.get_content_type()
        if content_type not in TEXT_TYPES:
            raise ValueError(f"This page is {content_type}, which cannot be read as text")
        raw = decode_body(headers, body)
        title = ""
        if content_type in ("text/html", "application/xhtml+xml"):
            parser = PageText()
            parser.feed(raw)
            text, title = parser.text(), " ".join(parser.title.split())
        else:
            text = raw
        chunk = text[offset:offset + PAGE_CHUNK]
        end = offset + len(chunk)
        return {"url": final_url, "status": status, "title": title, "text": chunk,
                "next_offset": end if end < len(text) else None, "download_truncated": truncated}

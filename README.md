# nexus-api-tool
A tool for the modding community to work with Nexus Mods pages through the Nexus Mods API.

A small command-line program for Windows and Linux (including SteamOS) that reads a Nexus Mods page and prints it as
JSON (UTF-8). Made to be easy for scripts and AI agents to call.

Most commands only read. These ones write something:

- `dl-file` and `save-desc` save a file on your PC, where `--dest` says.
- Every request is logged in `nexus-api-tool-usage.jsonl` beside the program (see [Rate limits](#rate-limits)).
- `set-desc` replaces a mod page's description, after saving a backup of the current one on your PC.
- `upload-file` adds a file to a mod page.

`set-desc` and `upload-file` change the mod page straight away, so try them with `--dry-run` first.

## Setup

Set one environment variable to your personal API key, from nexusmods.com > Site preferences > API Keys:

```
setx NEXUS_API_KEY "your key"
```

On Linux, put it in your shell's start-up file (for example `~/.bashrc`):

```
export NEXUS_API_KEY="your key"
```

The name is fixed, so the same setup works for everybody. The key is sent only to the Nexus API and is never printed.

**Linux:** unpack `nexus-api-tool-<version>-linux-x86_64.tar.gz` anywhere and run `./nexus-api-tool`, or copy it into a
folder on your `PATH` (such as `~/.local/bin`). It needs glibc 2.38 or newer (Ubuntu 24.04, current SteamOS and Arch)
and nothing else. It uses the system's certificate store; if yours is somewhere unusual, set `SSL_CERT_FILE` to the
bundle.

## Commands

```
nexus-api-tool <command> <mod id> [arguments] [--game <domain|id>]
nexus-api-tool <command> --list <file> [options]
nexus-api-tool --usage [--verbose] [--per s|m|h|d]
```

The mod id is the number in the mod page's URL. The game is a Nexus domain (`skyrim`, `skyrimspecialedition`) or a game
number. Without `--game` it comes from the `NEXUS_GAME_ID` environment variable, and without that it is
`skyrimspecialedition`.

| Command | Returns | API (key needed for v1 and v3) |
|---|---|---|
| `desc <mod>` | name, author, uploader, version, status, summary, description | v1 |
| `changelog <mod>` | the changelog, per version | v1 |
| `files <mod>` | every non-archived file, grouped into `main`, `update`, `optional`, `miscellaneous`, `old` | GraphQL |
| `archived-files <mod>` | the same for `archived` and `removed` files | GraphQL |
| `file-note <mod> <file#>` | the note on one file | GraphQL |
| `contents <mod> <file#>` | the files inside one archive, with its plugins, BSAs and `single_plugin` | GraphQL; v1 + content preview for files GraphQL hasn't indexed yet |
| `dl-file <mod> <file#> --dest <path>` | downloads the file (needs a Premium account) | v1 + the download |
| `reqs <mod>` | the mods, external links and DLC this mod requires, and `has_requirements` | GraphQL |
| `dependents <mod>` | the mods that require this mod | GraphQL |
| `list-mods <user>` | the mods a user uploaded for the game, newest first | GraphQL |
| `mods <mod>[,<mod>...]` | name, author, uploader, version, status and more for many mods at once; see [Many mods at once](#many-mods-at-once-mods) | GraphQL |
| `updated-since <date>` | every mod of the game updated after a date (`--until <date>` for a window); see [What changed since a date?](#what-changed-since-a-date-updated-since) | GraphQL |
| `search-files --ext .esp` | every archive file on Nexus with that extension or exact file name, in a range of mods; see [Which mods ship a file?](#which-mods-ship-a-file-search-files) | GraphQL |
| `check-updates <patch>` / `check-updates --pairs <file>` | which source mods have a file newer than your patch; see [Is my patch out of date?](#is-my-patch-out-of-date-check-updates) | GraphQL |
| `save-desc <mod> --dest <path>` | saves the description page as a BBCode text file | v3 |
| `set-desc <mod> --file <path>` | **replaces** the description page with a BBCode text file | v3 |
| `upload-file <mod> --file <path> --name <label> --file-version <v>` | uploads an archive | v3 + an upload Cloudflare limits |

`--help --verbose` lists how many calls each command makes, and how many runs a minute, an hour and a day the pacing and
the API limits allow.

Each file has `file_id`, `label`, `version`, `category`, `uploaded`, `uploaded_timestamp`, `note`, `file_name`,
`size_bytes`, `size_kb` and `primary`. Within a category, the newest comes first. `file_name` is null for newer uploads,
where Nexus doesn't report it in the file list. These three commands also work on unpublished mods; `desc` and `changelog`
don't, because only the older API offers them and it refuses those mods.

`desc`, `changelog` and `file-note` return the text as Nexus stores it (BBCode), which is what `save-desc` and
`set-desc` round-trip. `--plain` returns readable text instead: links as `text (url)`, list items as `- item`, headings
and spoiler titles on their own lines, images dropped, videos as `[video: url]`, byte-order marks and zero-width
characters removed, and runs of blank lines collapsed to one. Bracketed text that isn't a BBCode tag (`[WIP]`) stays.

`--dest` is a folder (it must exist, or end in `\`) or a file name. An existing file is only replaced with `--force`;
`--skip-existing` leaves it and reports the item as skipped. `--max-size <size>` (bytes, or `500KB`, `200MB`, `2GB`) skips
bigger files before anything is downloaded. The download is written to `<name>.part` and renamed once its size has been
checked. The output always gives `file_name` (Nexus's name for the file, also when the file list shows none) and
`saved_as`.

### Many items at once: `--list`

```
nexus-api-tool dl-file --list files.txt --dest D:\Downloads\ --skip-existing --max-size 200MB
nexus-api-tool reqs --list mods.txt
```

Each line of the file holds what the command takes: a mod id, a mod id and a file number, or a user name, separated by
spaces or commas. `#` starts a comment. It works with the read and download commands: `desc`, `changelog`, `files`,
`archived-files`, `file-note`, `contents`, `dl-file`, `reqs`, `dependents`, `list-mods` and `save-desc` (`mods --list` is
one batched run instead; see [Many mods at once](#many-mods-at-once-mods)). The output is one
JSON object per line: `line`, `args`, `ok`, and `result` or `error`. A failed item doesn't stop the others; a rate limit
does, so the run can be resumed from that line. Blank lines and comments are skipped. Any other line is an item, so a
header line (`mod_id file_id`) or a line with a wrong value shows as a failed item with its `error`, and the run goes on.
Quotes around values are ignored, so a CSV with `"123","456"` reads too. The exit code is 1 if any item failed. A bad
option (say `--max-size 5XB`) applies to every line and stops the run with exit code 2.

### Limits

`reqs`, `dependents` and `list-mods` can be very long: USSEP has over 2,500 dependents. So one call returns 50 entries
by default and at most 200 (`--limit`), which is at most 4 API requests. The output has `total`, `offset`, `returned` and
`next_offset`; pass `--offset <next_offset>` to continue, and stop when it is `null`.

The other read commands are a single request, except `dl-file`, which makes two plus the download.

### Many mods at once: `mods`

```
nexus-api-tool mods 266,12604,3863
nexus-api-tool mods --list mod_ids.txt
```

One GraphQL request per 50 mods (`legacyModsByDomain`), instead of one v1 request per mod with `desc`. Every request
passes the number of ids as `count`: without it the API returns only its default page of 20 and drops the rest
without saying so. If a response still says it holds more mods than it returned, the run stops with exit code 1 rather
than report a short list.

The output is one JSON object: `game`, `requested` (distinct ids), `returned`, `not_found` (ids GraphQL didn't return:
a wrong id, a mod of another game, or a mod GraphQL won't show), and `mods`, in the order asked, each with `mod_id`,
`name`, `author`, `uploader`, `uploader_id`, `version`, `status` (`published`, `hidden`, `removed`... as Nexus gives it),
`adult`, `created`, `updated` and `summary`. The API has no language field for a mod, so there is none here. `not_found`
doesn't change the exit code.

`--list <file>` takes every id in the file (spaces, commas or lines between them, `#` comments) and still makes one
request per 50. Unlike other commands' `--list`, it prints one object for the whole file. A value that isn't a mod id
(a header line, say) is listed under `invalid` with its line, the other ids are still looked up, and the exit code is 1.

### Which mods ship a file? `search-files`

```
nexus-api-tool search-files --name Telengard.esp
nexus-api-tool search-files --ext .esp --mod-range 12688-12688
nexus-api-tool search-files --name AHZmoreHUD.esp --max-results 5000
```

Searches Nexus's index of archive contents: the files inside every uploaded archive. `--ext` takes an extension
(`.esp`, `esp`) and `--name` an exact file name, without its folder (`AHZmoreHUD.esp`; upper or lower case doesn't
matter); at least one of them is needed. The API's wildcard filter doesn't match `*` or `?` patterns (tested
2026-12-01: every pattern returns nothing), so give the whole name.
`--mod-range A-B` limits it to mods A to B (default: all). It returns at most 1,000 files unless `--max-results` says
otherwise (1 to 10,000).

One GraphQL request per 80 files. The index only serves the first 10,000 results of one search, so a range with more
is split in halves until each part fits (one more request per split). The output is one JSON object: `game`,
`extension`, `name`, `mod_range`, `total`, `returned`, `truncated` (with a `note` when `--max-results` stopped it),
and `files`, each with `mod_id`, `file_id`, `path` (inside the archive) and `size`. Files of archives that Nexus hasn't
indexed yet aren't found. It doesn't run from `--list`.

### What changed since a date? `updated-since`

```
nexus-api-tool updated-since 2026-10-11
nexus-api-tool updated-since 2026-11-30T00:00:00 --until 2026-11-30T06:00:00 --game skyrim
nexus-api-tool updated-since 1796083200 --max-results 500
```

Every mod of the game whose page was updated after the date, and at or before `--until` when given, oldest update
first. A date is `2026-10-11` (midnight), `2026-10-11T10:04:39` (a trailing `Z` is fine) or Unix seconds, always UTC.
"Updated" is Nexus's `updatedAt`: a new file, an edited page or a changed status all count. Useful for bringing a
local mirror of Nexus data up to date.

One GraphQL request per 80 mods (the most the API returns in one page), plus one for the total. The pages are cut by
time, not only by offset: each one starts at the last update time already seen and repeats are dropped, so a mod that
gets updated while the run pages can't push another out of view. It returns at most 100,000 mods unless
`--max-results` says otherwise (1 to 1,000,000).

The output is one JSON object: `game`, `since`, `until`, `total` (what the API counted when the run started),
`returned`, `truncated` (with a `note` when `--max-results` stopped it), and `mods`, each with `mod_id`, `name`,
`version`, `author`, `uploader`, `status`, `adult`, `created` and `updated`. `returned` can differ a little from
`total` when mods are updated during the run. It doesn't run from `--list`.

### Is my patch out of date? `check-updates`

```
nexus-api-tool check-updates 123456            the mods that patch 123456 requires are the sources
nexus-api-tool check-updates 123456:987654     the same, compared with that one file of the patch
nexus-api-tool check-updates --pairs pairs.txt
```

For each source mod and patch, it finds the patch's newest file (or the named file) and lists the source's files
uploaded after it, oldest first, with each one's `version`, `category`, `uploaded` and `changelog` (the file's changelog
lines, or `null` when the author gave none; the pair then has `changelog_missing: true`). Removed files count on
neither side; archived ones do, since a source version uploaded and then replaced after your patch still matters.

`pairs.txt` has one pair per line, `<source mod> <patch mod>` or `<source mod> <patch mod>:<file#>`; `#` starts a
comment. A line that isn't a pair stops the run with exit code 2 before any request. Without `--pairs`, the sources are
the patch's own Nexus requirements (at most 200); external requirements and mods of another game are listed under
`skipped`.

The output has `checked`, `newer` (how many sources are newer), `failed`, `updates_found`, and `pairs`: per pair
`source_mod_id`, `source_name`, `patch_mod_id`, `patch_name`, `patch_file_id`, `patch_file_version`, `patch_uploaded`,
`ok`, `newer`, `source_version`, `source_updated` and `newer_files`. A pair that can't be checked (a mod GraphQL
doesn't return is `not_found`, a patch file that doesn't exist) has `ok: false` and `error`.

Exit codes: `0` no source is newer, `4` at least one is (`updates_found: true`), `1` a pair couldn't be checked (this
wins over 4; the JSON is still printed), `2` bad arguments, `3` rate limited. It uses GraphQL only: one request for the
requirements (without `--pairs`), one per 50 mods for names and versions, and one file list per patch and per source.

## Rate limits

The Nexus Mods API allows 2,000 requests an hour and 20,000 a day per API key; v1 and v3 are counted separately. That
is 0.56 a second, 33.3 a minute, 2,000 an hour, or 48,000 a day at the hourly rate, so the daily limit comes first.
GraphQL has no published limit and reports none.

The tool spaces its requests out by itself: queries 1 per 3 seconds, downloads 1 per 4 seconds, uploads 1 per 31
seconds, also across separate runs. `--interval <seconds>` replaces those gaps for one run (`0` = no pause).

Cloudflare's upload limit is inconsistent with their stated instructions e.g. "retry_after: 30". Once this limit is
tripped Cloudflare may impose a limit of 4/hour.

When a request is refused for a rate limit, the tool stops with exit code 3, says whether Nexus Mods or Cloudflare
refused it, and gives `retry_after` in seconds.

`--usage` (also `--rate`, `--rates`, `--limits`, or `--limit` with no command) reports the requests of the last hour, by
API, and what Nexus Mods last said is left of the limits. Uploads have their own section: upload limits are handled by
Cloudflare. `--verbose` adds a breakdown by command; `--per s|m|h|d` (or `sec`, `second`, `min`, `minute`, `hr`, `hour`,
`day`) sets the window.

The data comes from two files beside the program, or, when that folder can't be written, in
`%LOCALAPPDATA%\nexus-api-tool` (Windows) or `~/.local/share/nexus-api-tool` (Linux; `$XDG_DATA_HOME` if set)
(the `NEXUS_API_TOOL_DATA_DIR` environment variable names another folder; the tests use that):
`nexus-api-tool-usage.jsonl` (every request: time, command, API, status, and the limits Nexus reported) and
`nexus-api-tool-state.json` (the time of the last request of each kind, and the last reported limits). The log keeps
8 days (at most the newest 4 MB of them) once it passes 8 MB.

### Changing a description page

```
nexus-api-tool save-desc 12345 --dest page.bbcode
nexus-api-tool set-desc 12345 --file page.bbcode --dry-run
nexus-api-tool set-desc 12345 --file page.bbcode
```

The text file is plain BBCode in UTF-8, with ordinary line breaks. `set-desc`:

1. Checks the file. HTML tags and entities such as `<br />` or `&amp;` are refused, because Nexus escapes what it is sent and
   they would show on the page as literal text. `--allow-html` overrides this when they really are meant to be shown.
2. Backs up the current page. If the backup can't be written, nothing is changed. `<id>-<time>-description.bbcode` can be
   given back to `set-desc` to restore the page; `.raw.txt` is the text exactly as Nexus stored it. They go in
   `nexus-api-tool-backups` next to your file, or in `--backup-dir`.
3. Replaces the page and reads it back to confirm it matches.

`--dry-run` does the check and the backup and stops. The page's summary isn't touched.

### Description projects: a page kept as sections

A mod's description can be kept as a folder of BBCode files, one per section, and built into the page from there.
Change one section without touching the rest, reuse blocks across mods, and start new pages from templates.

**Where they live.** Set the projects folder once:

```
nexus-api-tool settings --projects-root D:\Modding\Descriptions
```

It's stored in `nexus-api-tool-settings.json` beside the program (or in the data folder above). Every `desc-` command also takes `--root <folder>` instead.
A mod's project is `<projects root>\<game>\<mod id>\`: `page.json` and one `.bbcode` file per part.

**Section markers.** Each section's heading line starts with an empty link to an anchor:

```
[url=#nat-s-install][/url][size=5][b]Installation[/b][/size]
[url=#nat-ss-install-manual][/url][size=4][b]Manual install[/b][/size]
```

`nat-s-<section>` starts a section, `nat-ss-<section>-<subsection>` a subsection of it. Ids are 1-40 characters of
a-z, 0-9 and `_`. The marker shows nothing on the page, carries the id, and stays in place when the page is edited
on the site (other empty tags are removed by the site's editor; unknown tags show as text). Text before the first
marker is the `preamble`, so `preamble` can't be a section id.

**page.json**

```json
{
  "mod_id": 12345, "game": "skyrimspecialedition", "template": "standard",
  "vars": {"name": "My Mod", "author": "me"},
  "heading": {"section": "[size=5][b]{{title}}[/b][/size]", "subsection": "[size=4][b]{{title}}[/b][/size]"},
  "preamble": "preamble.bbcode",
  "sections": [
    {"id": "intro", "title": "About {{name}}", "file": "intro.bbcode",
     "subsections": [{"id": "install", "title": "Installation", "file": "intro.install.bbcode"}]},
    {"id": "credits", "title": "Credits", "file": "credits.bbcode"}
  ]
}
```

A section's heading is built from the `heading` style and its `title`; a section with its own `"heading"` keeps that
text exactly (`desc-init` and `desc-pull` write headings that way, so a page reads back unchanged).

**Templates.** `<projects root>\templates\<name>\` has the same layout as a project, plus an optional
`"description"` in its page.json and a `partials\` folder. `<projects root>\templates\_shared\` holds partials for
every template. In any section file, heading or title:

- `{{name}}` is a variable from `"vars"`; `{{mod_id}}` and `{{game}}` are always there. `desc-new` fills `name`,
  `summary`, `version` and `author` from the mod page when the template leaves them empty.
- `{{> credits}}` inserts the partial `credits.bbcode`: the project's `partials\` first, then the template's, then
  `_shared\`.
- `\{{` is a literal `{{`.

A variable or partial that isn't there stops the build and is named in the error, so nothing goes out with a
placeholder left in it.

**Workflow**

```
nexus-api-tool desc-init 12345                  start from the live page (or --from-file <saved page>)
nexus-api-tool desc-new 12345 --template standard
nexus-api-tool desc-set 12345 intro.install --file install.bbcode
nexus-api-tool desc-build 12345                 writes build\description.bbcode in the project
nexus-api-tool desc-diff 12345                  which parts differ from the page
nexus-api-tool desc-push 12345 --dry-run        backs up and checks, sends nothing
nexus-api-tool desc-push 12345                  replaces the page
```

`desc-build` checks that there is no HTML, warns about BBCode tags that don't pair up, and checks that the built page
splits back into the same parts. `desc-push` keeps a copy of what it pushed; if the page has been edited on the site
since, the push is refused and lists the changed parts. That copy is written as soon as the site accepts the new text,
so a failed read-back afterwards doesn't block the next push. `desc-pull --write` takes the site's version of the
parts that changed there into the project: only those files and their page.json entries are written, every other part
keeps its file, title and template expressions, and what is overwritten is copied to `backups\pull-<time>\` first. A
changed part whose file, title or heading uses template expressions is not overwritten unless you add `--force`;
`--force` on `desc-push` replaces the site's edits instead. `desc-split --file <page>` shows how a saved page splits.

### Uploading files

```
nexus-api-tool upload-file 12345 --file "My Mod 1.2.7z" --name "My Mod" --file-version 1.2 --dry-run
nexus-api-tool upload-file 12345 --file "My Mod 1.3.7z" --name "My Mod" --file-version 1.3 --replaces 67890 --changelog "Fixed a thing"
```

Without `--replaces` the archive becomes a new file. With it, the archive becomes a new version of that file and the old
one is archived. `--replaces` takes the file number from the `files` command. Other options: `--category` (`main`,
`optional` or `miscellaneous`), `--note`, `--changelog` and `--set-mod-version`.

Names may use letters, digits, spaces and `_ ' ( ) . -`, up to 50 characters. Versions may use letters, digits and `. -`.
Archives must be under 100 MiB. `--dry-run` checks everything and uploads nothing.

If a step fails after the file was created (the changelog, or a rate limit), the output still says so: stdout has the
JSON with `"uploaded": true`, the file's `result` and the `error`, and stderr says the file WAS uploaded. Don't run the
command again then: that uploads a second copy. A failure after the archive was sent but before a file was created
gives `"uploaded": false` and the `upload_id`.

Uploads and page changes show on the mod page right away, so try `--dry-run` first.

An option that takes a value (`--name`, `--file-version`, `--note`, `--backup-dir`...) refuses an empty value and a value
that starts with `--`, so a forgotten value can't swallow the next option, such as `--dry-run`, and make the change for
real. For a value that really starts with `--`, write `--note=--value`.

## Exit codes

`0` ok, `1` the request failed, `2` bad arguments, `3` rate limited (by Nexus Mods or Cloudflare; the error says which and
how long to wait), `4` only from `check-updates`: a source mod has a file newer than the patch. Errors go to stderr, in plain words; a rate limit also prints `error`, `rate_limited_by` and
`retry_after` as JSON on stdout.

## Building

Needs Visual Studio's C++ tools, CMake, Ninja and vcpkg (`VCPKG_ROOT` set):

```
build.cmd
```

On Linux: GCC 13 or newer, CMake, Ninja and vcpkg (`VCPKG_ROOT` set). vcpkg builds curl and OpenSSL at the versions
`vcpkg.json` pins; `NAT_STATIC_LIBSTDCXX` links libstdc++ in too, as the release does:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DNAT_STATIC_LIBSTDCXX=ON \
      -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build && ctest --test-dir build
```

`build.cmd` also runs the tests (`ctest`). They never touch the network or the real data folder: each test gets its own
data folder under `build\test_data`, a dummy API key, and a replay file (`tests\replay\`) that answers every request
instead of Nexus Mods (`NEXUS_API_TOOL_REPLAY`; a request no rule answers fails).

The result is `build\nexus-api-tool.exe` (Linux: `build/nexus-api-tool`), a single file with no runtime dependencies. On a machine with a firewall
that asks about new programs, it has to be allowed to reach the internet the first time.

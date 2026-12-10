"""Report locations of common risks in the index or a commit, without printing values."""

import argparse
import json
import os
from pathlib import PurePosixPath
import re
import subprocess
import sys


LOCAL_PATH = re.compile(
    r"\b[A-Za-z]:[\\/]|(?<![:\\/\w])(?:\\{2,}|//)[\w.$-]+[\\/][\w.$-]+"
    r"|(?<![\w/])/(?:Users|home)/[^\s/]+|(?<![\w/])/(?:root|mnt/[a-z])/"
)
PRIVATE_KEY = re.compile(r"-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----")
TOKEN = re.compile(
    r"(?<![A-Za-z0-9])(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{22,}"
    r"|(?:AKIA|ASIA)[A-Z0-9]{16}|sk-(?:proj-)?[A-Za-z0-9_-]{20,}"
    r"|xox[baprs]-[A-Za-z0-9-]{12,}|eyJ[\w-]{8,}\.[\w-]{8,}\.[\w-]{8,})(?![A-Za-z0-9])"
)
ASSIGNMENT = re.compile(
    r"(?i)\b[\w.-]*?(?:api[_-]?key|access[_-]?key(?:[_-]?id)?|private[_-]?key|"
    r"token|secret(?:[_-]?key)?|password|passwd|pwd)"
    r"[\"']?\s*[:=]\s*(?:\"([^\"]*)\"|'([^']*)'|(\$\{[^}]+\}|[^\s#;,}\]]+))"
)
URL_CREDENTIAL = re.compile(r"\b[\w+.-]+://[^/@\s:]+:([^/@\s]+)@")
PLACEHOLDER = re.compile(
    r"(?ix)(?: <[^<>]+> | \$\{(?:env:)?[a-z_]\w*\} | \$(?:env:)?[a-z_]\w* | %[a-z_]\w*% | \*+ "
    r"| (?:your|example|dummy|placeholder|replace[_-]?me|change[_-]?me)(?:[-_ ].*)? )"
)
CONFIG_EXTENSIONS = {'.ini', '.cfg', '.conf', '.toml', '.yaml', '.yml', '.properties'}
HUNK = re.compile(rb"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")


def git(*args, cwd=None):
    result = subprocess.run(
        ['git', '--no-pager', '--literal-pathspecs', *args], cwd=cwd,
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        env={**os.environ, 'LC_ALL': 'C'}, check=True,
    )
    return result.stdout


def local_config(name):
    if name in {'.env', '.envrc', '.npmrc', '.pypirc', 'build_and_deploy.ini',
                'id_rsa', 'id_dsa', 'id_ecdsa', 'id_ed25519'}:
        return True
    if name.startswith('.env.'):
        return name not in {'.env.example', '.env.sample', '.env.template', '.env.dist'}
    return name.endswith(('.env', '.local.ini', '.pfx', '.p12', '.key'))


def line_risks(line, config):
    if LOCAL_PATH.search(line):
        yield 'machine-specific path'
    if PRIVATE_KEY.search(line) or TOKEN.search(line):
        yield 'private key or token'
    for match in ASSIGNMENT.finditer(line):
        quoted, single_quoted, bare = match.groups()
        value = quoted or single_quoted or bare
        if not value or PLACEHOLDER.fullmatch(value):
            continue
        if not bare or config or bare.startswith('${'):
            yield 'possible credential assignment'
            break
    if any(not PLACEHOLDER.fullmatch(m[1]) for m in URL_CREDENTIAL.finditer(line)):
        yield 'credential in URL'


def text_risks(raw, config):
    try:
        line = raw.decode('utf-8')
    except UnicodeDecodeError:
        yield 'non-UTF-8 content requires review'
    else:
        yield from line_risks(line, config)


def inspect_patch(patch, path):
    name = path.name.lower()
    if local_config(name):
        yield None, 'local configuration or credential file'
    if b'\0' in patch or any(line.startswith(b'Binary files ') for line in patch.split(b'\n')):
        yield None, 'binary content requires review'
        return
    config = name.startswith('.env') or name.endswith('.env') or path.suffix.lower() in CONFIG_EXTENSIONS
    number = None
    for raw in patch.split(b'\n'):
        header = HUNK.match(raw)
        if header:
            number = int(header[1])
        elif number is not None and raw.startswith(b'+'):
            addition = raw[1:]
            if addition.startswith((b'Subproject commit ', b'version https://git-lfs.github.com/spec/')):
                yield number, 'referenced content requires review'
            for reason in text_risks(addition, config):
                yield number, reason
            number += 1
        elif number is not None and raw.startswith(b' '):
            number += 1


def scan(revision):
    root = os.fsdecode(git('rev-parse', '--show-toplevel').rstrip(b'\n'))
    flagged = False
    if revision is None:
        diff = ['diff', '--cached']
        if git('ls-files', '--unmerged', '-z', cwd=root):
            raise ValueError('unmerged index')
    else:
        oid = git('rev-parse', '--verify', '--end-of-options', revision + '^{commit}',
                  cwd=root).strip().decode('ascii')
        message = git('log', '-1', '--no-show-signature', '--no-notes', '--format=%B',
                      '--encoding=UTF-8', oid, '--', cwd=root)
        for number, raw in enumerate(message.split(b'\n'), 1):
            for reason in text_risks(raw, config=True):
                print(f'<commit-message>:{number}  {reason}')
                flagged = True
        diff = ['diff-tree', '-r', '--root', '--no-commit-id', '--diff-merges=first-parent', oid]
    diff.extend(['--no-renames', '--no-ext-diff', '--no-textconv', '--no-color',
                 '--ignore-submodules=none', '--submodule=short'])
    paths = git(*diff, '--name-only', '--diff-filter=ACMT', '-z', '--', cwd=root)
    for raw_path in paths.split(b'\0'):
        if not raw_path:
            continue
        name = os.fsdecode(raw_path)
        location = json.dumps(name, ensure_ascii=False)
        name_risks = list(line_risks(name, config=True))
        if name_risks:
            location = '<redacted-path>'
            print(f'{location}  file name: {", ".join(name_risks)}')
            flagged = True
        patch = git(*diff, '-p', '-U0', '--', name, cwd=root)
        for number, reason in inspect_patch(patch, PurePosixPath(name)):
            suffix = f':{number}' if number is not None else ''
            print(f'{location}{suffix}  {reason}')
            flagged = True
    return int(flagged)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--commit', help='check this commit against its first parent')
    args = parser.parse_args()
    try:
        return scan(args.commit)
    except (OSError, ValueError, subprocess.CalledProcessError):
        print('Scan incomplete. Check Git state, revision and repository access.', file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())

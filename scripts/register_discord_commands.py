#!/usr/bin/env python3
"""
스마트 금고 디스코드 슬래시 명령 등록 (한 번만 돌리면 된다 — 명령을 바꿀 때만 다시)

- 등록하는 명령: /금고(조작 카드 다시 띄우기) · /열기 · /잠금 · /상태 («봉인» 은 2026-11-17 «잠금» 으로 바꿈)
  · /권한(사람 하나 → 사용자 관리 화면, 작업 «역할 주기/빼기» — 디스코드 관리자에게만 보인다)
  · /연결(금고 LCD·웹에 뜬 6자리로 금고를 이 서버에 묶기 — «서버 관리» 권한이 있는 사람에게만 보인다. 규칙은 rpi/safe_link.py)
  서버(rpi/sspi_server.py · cloud/server/server.py)의 DISCORD_SLASH 표와 이름이 같아야 한다.
- 값은 worker/.env 에서 읽는다: DISCORD_APP_ID · DISCORD_BOT_TOKEN (토큰은 출력하지 않는다)
- 전체 덮어쓰기(PUT)라 여기 없는 옛 명령은 지워진다.

  python3 scripts/register_discord_commands.py --dry-run   # 보낼 내용만 본다
  python3 scripts/register_discord_commands.py             # 등록
"""
import argparse
import json
import os
import sys
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DISCORD_API = "https://discord.com/api/v10"
UA = "DiscordBot (https://safe.hwaserbit.kr, 1.0)"

# contexts [0] = 서버 채널에서만 · integration_types [0] = 서버에 설치한 앱으로만
_BASE = {"type": 1, "contexts": [0], "integration_types": [0]}
COMMANDS = [
    dict(_BASE, name="금고", description="조작 카드를 채널 맨 아래에 다시 띄우기"),
    dict(_BASE, name="열기", description="원격 열기 · 15초 후 자동 잠금"),
    dict(_BASE, name="잠금", description="강제 잠금 · 디스코드로만 열리게 잠금"),
    dict(_BASE, name="상태", description="금고 상태 확인 · 나에게만 보임"),
    # default_member_permissions "8" = 디스코드 관리자 권한이 있는 사람에게만 보인다 (서버도 다시 확인한다)
    dict(_BASE, name="권한", description="금고 사용자 관리 · 역할·지문 등록 (관리자만)", default_member_permissions="8",
         options=[{"type": 6, "name": "대상", "description": "고를 사람", "required": True},
                  {"type": 3, "name": "작업", "description": "바로 할 일 (비우면 그 사람 화면만)", "required": False,
                   "choices": [{"name": "역할 주기", "value": "add"}, {"name": "역할 빼기", "value": "remove"}]}]),
    # default_member_permissions "32" = «서버 관리» 권한 (관리자도 포함) — 처음 받은 사람이 봇을 초대한 뒤 한 번 친다
    dict(_BASE, name="연결", description="금고를 이 서버에 연결 · 금고 LCD·웹에 뜬 6자리", default_member_permissions="32",
         options=[{"type": 3, "name": "코드", "description": "금고 LCD 나 웹 화면에 뜬 숫자 6자리", "required": True,
                   "min_length": 6, "max_length": 6}]),
]


def load_env(path):
    values = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                values[k.strip()] = v.strip()
    return values


def main():
    ap = argparse.ArgumentParser(description="디스코드 슬래시 명령 등록")
    ap.add_argument("--env", default=os.path.join(ROOT, "worker", ".env"), help="DISCORD_APP_ID·DISCORD_BOT_TOKEN 이 든 파일")
    ap.add_argument("--dry-run", action="store_true", help="보내지 않고 내용만 출력")
    args = ap.parse_args()

    if args.dry_run:
        print(json.dumps(COMMANDS, ensure_ascii=False, indent=2))
        return 0

    env = load_env(args.env)
    app_id, token = env.get("DISCORD_APP_ID", ""), env.get("DISCORD_BOT_TOKEN", "")
    missing = [k for k, v in (("DISCORD_APP_ID", app_id), ("DISCORD_BOT_TOKEN", token)) if not v]
    if missing:
        print(f"[설정 오류] {args.env} 에 {', '.join(missing)} 가 없습니다", file=sys.stderr)
        return 2

    req = urllib.request.Request(
        f"{DISCORD_API}/applications/{app_id}/commands",
        data=json.dumps(COMMANDS).encode("utf-8"), method="PUT",
        headers={"Authorization": f"Bot {token}", "Content-Type": "application/json", "User-Agent": UA})
    try:
        with urllib.request.urlopen(req, timeout=15) as res:
            result = json.loads(res.read())
    except urllib.error.HTTPError as e:
        print(f"[등록 실패] HTTP {e.code} {e.read()[:300].decode('utf-8', 'replace')}", file=sys.stderr)
        return 1

    for cmd in result:
        print(f"[등록됨] /{cmd['name']} id={cmd['id']}")
    # 채널 카드를 봇이 올리고 고치므로 봇까지 설치한다 — 권한 = 채널 보기·메시지 보내기·링크 첨부·기록 보기 (84992)
    #   + 채널 관리(16)·역할 관리(268435456) — «/연결» 때 #금고 채널·«금고 사용자» 역할을 만든다 (rpi/safe_link.py INVITE_PERMISSIONS)
    print(f"서버에 앱 설치: https://discord.com/oauth2/authorize?client_id={app_id}"
          f"&scope=bot+applications.commands&permissions={84992 + 16 + 268435456}&integration_type=0"
          f"  (처음 받은 사람용 주소: https://safe.hwaserbit.kr/invite)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

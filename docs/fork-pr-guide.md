# 포크 → PR 기여 안내 (smart-safe)

> **요약**: 팀원은 `embedded-bigshort/smart-safe` 를 자기 깃허브 계정으로 **포크**해서 작업하고, 변경은 **PR(풀 리퀘스트)** 로만 보냅니다. main 머지는 관리자 `devhwaseop` 만 합니다.
> 처음 한 번 2장을 따라 준비하고, 그다음부터는 매번 3장 흐름을 4장에서 고른 도구(터미널·GitHub Desktop·VS Code)로 따라 하면 됩니다.

## 목차

1. [왜 포크 방식인가](#1-왜-포크-방식인가)
2. [처음 한 번 준비](#2-처음-한-번-준비)
3. [매번 작업 흐름 — 한눈에](#3-매번-작업-흐름--한눈에)
4. [도구별 따라 하기](#4-도구별-따라-하기)
5. [포크를 원 저장소와 맞추기 · 충돌 해결](#5-포크를-원-저장소와-맞추기--충돌-해결)
6. [PR 작성법](#6-pr-작성법)
7. [리뷰어 지정 — 무엇이 자동이고 무엇을 해야 하나](#7-리뷰어-지정--무엇이-자동이고-무엇을-해야-하나)
8. [커밋 메시지 규칙](#8-커밋-메시지-규칙)
9. [자주 하는 실수와 해결](#9-자주-하는-실수와-해결)
10. [하면 안 되는 것](#10-하면-안-되는-것)
11. [참고한 공식 문서](#11-참고한-공식-문서)

---

## 1. 왜 포크 방식인가

팀원 계정은 원 저장소에 **읽기(read) 권한**만 갖습니다. GitHub 역할표상 읽기 권한으로도 저장소를 포크하고, 그 포크에서 원 저장소로 PR 을 보낼 수 있습니다. 하지만 원 저장소에 직접 푸시하거나 PR 을 머지하려면 쓰기(write) 이상 권한이 필요해서 둘 다 할 수 없습니다. 그래서 작업은 각자의 포크(내 계정 아래 생기는 저장소 사본)에서 하고, 완성된 변경만 PR 로 보냅니다. 팀원 변경이 main 에 들어가는 길은 관리자 `devhwaseop` 의 PR 머지뿐입니다. 팀원 계정은 원 저장소에 푸시할 수 없으니 main 이력을 덮어쓸 수도 없습니다. 이 저장소는 GitHub Free 조직의 private 저장소라 «브랜치 보호» 기능을 쓸 수 없습니다. 그래서 브랜치 보호 대신 이 권한 구조로 main 을 지킵니다.

### 이 문서에서 쓰는 말

| 말 | 뜻 | 터미널에서 부르는 이름 |
|---|---|---|
| 원 저장소 | `https://github.com/embedded-bigshort/smart-safe` | `upstream` |
| 내 포크 | `https://github.com/<내아이디>/smart-safe` | `origin` |
| 로컬 | 내 PC 에 받아 둔(클론한) 폴더 | — |
| 기능 브랜치 | `feature/solenoid` 처럼 작업 하나마다 새로 만드는 브랜치 | — |

`<내아이디>`·`<PR번호>` 처럼 꺾쇠로 감싼 자리는 꺾쇠 `< >` 까지 지우고 본인 값만 넣으세요. 꺾쇠를 남긴 채 터미널에 붙여 넣으면 셸이 `<` 를 다른 뜻으로 읽어 엉뚱한 오류가 납니다.

### 포크에 대해 알아 둘 것

- private 저장소의 포크는 **private** 으로 만들어집니다. 포크 하나만 따로 공개로 바꿀 수 없습니다.
- 원 저장소 소유자는 포크 네트워크의 포크를 모두 읽을 수 있습니다. 내 포크에 올린 것은 관리자도 볼 수 있다고 생각하세요.
- 원 저장소 접근 권한이 없어지면(예: 학기가 끝나 협업자에서 빠지면) **깃허브에 있는 내 포크는 삭제**됩니다. 내 PC 의 로컬 클론은 남습니다. 남기고 싶은 작업은 그 전에 PR 로 보내거나 로컬에 보관하세요.

---

## 2. 처음 한 번 준비

### 2-1. 설치할 것

1. **Git**
   - macOS: 터미널에서 `git --version` 을 치면, 없을 때 설치 안내가 뜹니다.
   - Windows: Git for Windows 를 설치합니다(https://git-scm.com).
2. 아래 셋 중 **편한 도구 하나 이상**
   - 터미널파: GitHub CLI `gh` (https://cli.github.com)
   - 버튼파: GitHub Desktop (https://desktop.github.com)
   - 편집기파: VS Code (https://code.visualstudio.com)
3. **PlatformIO** — VS Code 확장 «PlatformIO IDE». 빌드 확인에 꼭 필요합니다. GitHub Desktop 을 쓰더라도 빌드는 이걸로 합니다.

### 2-2. 포크 만들기 (웹)

1. 깃허브에 로그인한 상태로 `https://github.com/embedded-bigshort/smart-safe` 를 엽니다.
   - 주소가 404 로 나오면 초대받은 계정으로 로그인했는지, 초대를 수락했는지(https://github.com/embedded-bigshort/smart-safe/invitations) 확인하세요.
2. 화면 오른쪽 위의 **Fork** 버튼을 누릅니다.
3. «Create a new fork» 화면에서 다음을 확인합니다.
   - **Owner**: 본인 계정을 고릅니다. 조직은 고르지 않습니다(Free 조직으로는 private 저장소를 포크할 수 없습니다).
   - **Repository name**: `smart-safe` 그대로 둡니다.
   - «Copy the main branch only» 는 체크된 그대로 둡니다.
4. **Create fork** 를 누릅니다.
5. 주소가 `https://github.com/<내아이디>/smart-safe` 로 바뀌고, 저장소 이름 아래에 «forked from embedded-bigshort/smart-safe» 가 보이면 성공입니다.

> Fork 버튼이 회색이거나 눌러도 막히면 화면을 캡처해 관리자에게 알려 주세요(조직·저장소의 포크 허용 설정 문제일 수 있습니다).

### 2-3. 내 포크를 PC 로 가져오기 (클론 + upstream 연결)

쓰는 도구 하나만 따라 하면 됩니다.

#### 터미널 (gh 사용 — 가장 간단)

1. 깃허브 로그인을 합니다.

   ```bash
   gh auth login
   ```

   질문이 차례로 나옵니다(화살표 키로 고르고 Enter).
   1. GitHub.com 을 고릅니다.
   2. 프로토콜은 HTTPS 를 고릅니다.
   3. «Authenticate Git with your GitHub credentials?» 에는 Yes 를 고릅니다.
   4. «How would you like to authenticate GitHub CLI?» 에는 «Login with a web browser» 를 고릅니다.
   5. 터미널에 뜬 8자리 코드(XXXX-XXXX)를 복사하고 Enter 를 누릅니다.
   6. 열린 브라우저에 코드를 붙여 넣고 Authorize 를 누릅니다.

2. 작업할 폴더로 가서 **내 포크**를 클론합니다. gh 는 포크를 클론하면 원 저장소를 `upstream` 이라는 원격으로 자동으로 붙여 줍니다.

   ```bash
   gh repo clone <내아이디>/smart-safe
   cd smart-safe
   git remote -v
   ```

3. `git remote -v` 출력이 아래처럼 나오면 됩니다(fetch·push 두 줄씩 해서 네 줄).

   ```text
   origin    https://github.com/<내아이디>/smart-safe.git (fetch)
   origin    https://github.com/<내아이디>/smart-safe.git (push)
   upstream  https://github.com/embedded-bigshort/smart-safe.git (fetch)
   upstream  https://github.com/embedded-bigshort/smart-safe.git (push)
   ```

#### 터미널 (git 만 사용)

```bash
git clone https://github.com/<내아이디>/smart-safe.git
cd smart-safe
git remote add upstream https://github.com/embedded-bigshort/smart-safe.git
git remote -v
```

- 깃허브는 git 클론·푸시에 **계정 비밀번호를 받지 않습니다.** 로그인 창이 뜨면 그 창으로 로그인하면 됩니다.
- 터미널이 `Username for 'https://github.com':` 처럼 Username·Password 를 물으면 Ctrl+C 로 멈추세요. gh 를 설치해 `gh auth login`(위 gh 길 1단계)을 한 뒤 다시 클론합니다. gh 가 git 인증까지 같이 잡아 줍니다.
- GitHub Desktop·VS Code 사용자는 각 도구의 깃허브 계정 로그인으로 같은 일이 됩니다.

#### GitHub Desktop

1. 먼저 Desktop 에 깃허브 계정으로 로그인돼 있어야 합니다. 그래야 private 포크가 목록에 보입니다.
2. **File → Clone repository...** → **GitHub.com** 탭에서 `<내아이디>/smart-safe` 를 고릅니다. Local path 를 정하고 **Clone** 을 누릅니다.
3. «How are you planning to use this fork?» 가 나오면 **To contribute to the parent project** 를 고릅니다. 이걸 골라야 PR 이 원 저장소로 갑니다.
4. 나중에 바꾸려면 **Repository → Repository settings... → Fork Behavior** 에서 «To contribute to the parent repository» 를 고르고 **Save** 를 누릅니다.
5. 평소 최신화는 웹 «Sync fork» → Desktop «Pull origin» 으로 하지만, 9장 복구 명령은 upstream 원격을 씁니다. Desktop 사용자도 2-4 처럼 터미널을 열어 아래를 한 번 실행해 두세요. "already exists" 가 나오면 이미 있는 것입니다.

   ```bash
   git remote add upstream https://github.com/embedded-bigshort/smart-safe.git
   ```

#### VS Code

1. 명령 팔레트(macOS `⇧⌘P` / Windows `Ctrl+Shift+P`)에서 **Git: Clone** 을 실행합니다.
2. 주소로 `https://github.com/<내아이디>/smart-safe.git` 을 붙여 넣고, 저장할 폴더를 고른 뒤 열기를 누릅니다. 깃허브 로그인 창이 뜨면 허용합니다.
3. upstream 원격을 추가합니다. 소스 제어 보기의 **…(More Actions) → Remotes → Add Remote** 를 누르거나, 명령 팔레트에서 **Git: Add Remote** 를 실행합니다.
   - 주소: `https://github.com/embedded-bigshort/smart-safe.git`
   - 이름을 물으면: `upstream`

### 2-4. 커밋 이름·이메일과 pull 방식을 «이 저장소에만» 설정

저장소 폴더의 터미널에서 실행합니다. 어떤 도구를 쓰든 이 단계는 같습니다.
- GitHub Desktop: **Repository** 메뉴의 «Open in …»(터미널 열기) 항목
- VS Code: **Terminal → New Terminal**

```bash
git config --local user.name "본인 이름"
git config --local user.email "깃허브에 등록한 이메일"
git config --local pull.rebase false
git config --local --get user.name
git config --local --get user.email
```

- `--local` 은 **이 저장소에만** 적용된다는 뜻입니다. 다른 저장소나 PC 전체 설정은 바뀌지 않습니다.
- `pull.rebase false` 는 `git pull` 이 갈라진 이력을 만나면 합치는(merge) 방식으로 받으라는 설정입니다. 이게 없으면 9-6 같은 상황에서 `git pull` 이 «Need to specify how to reconcile divergent branches» 로 멈춥니다.
- 이메일은 깃허브 계정에 등록된 주소여야 커밋이 내 계정으로 연결됩니다. 등록 주소는 프로필 사진 → **Settings** → 사이드바 «Access» 의 **Emails** 에서 볼 수 있습니다.
- 실제 메일 주소를 감추고 싶으면, 같은 화면에서 «Keep my email addresses private» 를 켭니다. 그리고 거기 보이는 `…@users.noreply.github.com` 꼴의 주소를 쓰면 됩니다. 이걸 켰는데 실제 주소로 커밋하면 푸시가 거절될 수 있습니다(9-7).

### 2-5. 준비가 끝났는지 확인

1. `git remote -v` 에 `origin`(내 포크)과 `upstream`(원 저장소)이 둘 다 보여야 합니다. 어느 도구를 쓰든 같습니다.
2. 처음 빌드를 한 번 해서 `[SUCCESS]` 가 나오는지 봅니다(4장 3단계). 첫 빌드는 라이브러리를 내려받느라 오래 걸립니다.
   - `pio run` 은 `platformio.ini` 가 있는 저장소 최상위 폴더에서 칩니다.
   - VS Code 는 그 폴더 자체를 열어야(File → Open Folder) PlatformIO 버튼이 나옵니다.

---

## 3. 매번 작업 흐름 — 한눈에

```text
 원 저장소 main ──(1 최신화)──▶ 로컬 main ──(2 브랜치)──▶ feature/solenoid
       ▲                                                   │ 3 빌드 · 4 커밋
       │ 머지(관리자)                                        ▼
       └──── 6 PR ◀──── 내 포크 feature/solenoid ◀──(5 푸시)─┘
                         (7 리뷰 반영 = 같은 브랜치에 추가 푸시)
                         (8 머지 후 정리)
```

1. 원 저장소 main 최신화
2. 기능 브랜치 만들기
3. PlatformIO 빌드 확인(10장)
4. 커밋(8장)
5. 내 포크(`origin`)로 푸시
6. 원 저장소 `main` 으로 PR 열기(6장)
7. 리뷰 반영 — 같은 브랜치에 추가 푸시
8. 머지 후 정리

> **규칙 두 개**: ① main 에는 절대 직접 커밋하지 않습니다. ② 한 브랜치 = 한 작업 = 한 PR.
>
> 브랜치 이름은 영문 소문자와 하이픈으로 짓습니다. 기능 `feature/solenoid`, 버그 `fix/door-sensor-debounce`, 문서 `docs/wiring` 꼴입니다.

---

## 4. 도구별 따라 하기

### 4-1. 터미널 (git · gh)

1. **main 최신화**: 5-3 의 네 줄을 실행합니다(그 전에 5-1 의 주의를 봅니다).

2. **기능 브랜치 만들기**

   ```bash
   git switch -c feature/solenoid
   ```

3. **빌드 확인**

   ```bash
   pio run
   ```

   - `platformio.ini` 가 있는 저장소 최상위 폴더(`cd smart-safe` 한 그 자리)에서 칩니다.
   - `platformio.ini` 의 기본 환경이 `esp32dev` 라서 `pio run` 만 쳐도 그 환경으로 빌드됩니다. 명시하려면 `pio run -e esp32dev` 를 씁니다.
   - 끝에 `[SUCCESS]` 가 찍히면 통과입니다. `[FAILED]` 면 오류를 고친 뒤 다시 빌드합니다.
   - 보드가 있으면 `pio run -e esp32dev -t upload` 로 올려서 실기 동작까지 보면 더 좋습니다.
   - `pio` 명령을 찾을 수 없다고 나오면 아래 둘 중 하나로 실행합니다.
     - VS Code PlatformIO 사이드바 → Quick Access → Miscellaneous → **PlatformIO Core CLI** 로 연 터미널에서 실행
     - 설치 경로로 직접 실행
       - macOS·Linux: `~/.platformio/penv/bin/pio run`
       - Windows: `%USERPROFILE%\.platformio\penv\Scripts\pio.exe run`

4. **커밋**

   ```bash
   git status
   git add src/main.cpp
   git diff --staged
   git commit -m "솔레노이드 모듈 구현 - 통전 2.5초 자동 차단·잠김 상태 출력"
   ```

   - `git add .` 로 몽땅 담지 말고, 바꾼 파일을 **골라** 담습니다. 비밀값이나 빌드 찌꺼기가 섞여 들어가는 걸 막기 위해서입니다.
   - `git diff --staged` 로 담긴 내용을 한 번 훑어보고 커밋합니다.
   - 본문을 덧붙이려면 `git commit -m "첫 줄" -m "부가 설명"` 처럼 씁니다.

5. **내 포크로 푸시**

   ```bash
   git push -u origin feature/solenoid
   ```

   - `-u` 는 처음 한 번만 붙입니다. 이후엔 `git push` 만 치면 됩니다.

6. **PR 열기**

   처음에는 브라우저에서 확인하며 여는 방법을 권합니다.

   ```bash
   gh pr create --repo embedded-bigshort/smart-safe --base main --head <내아이디>:feature/solenoid --web
   ```

   브라우저가 열리면 다음을 확인하고 **Create pull request** 를 누릅니다.
   - base repository 가 `embedded-bigshort/smart-safe`, base 가 `main` 인지
   - 제목·본문(6장)

   터미널에서 바로 열려면 `--web` 대신 `--title`·`--body-file` 을 줍니다.
   - 6-2 양식을 저장소 폴더 **밖에** `pr-body.md` 로 저장해 채웁니다(저장소 폴더 바로 위 폴더). 저장소 안에 두면 커밋에 섞여 들어갈 수 있습니다.
   - 저장소 폴더에서 아래를 실행하면 `../pr-body.md` 가 그 파일을 가리킵니다.

   ```bash
   gh pr create --repo embedded-bigshort/smart-safe --base main --head <내아이디>:feature/solenoid \
     --title "솔레노이드 모듈 구현 - 통전 2.5초 자동 차단·잠김 상태 출력" \
     --body-file ../pr-body.md
   ```

7. **리뷰 반영**

   ```bash
   pio run
   git add src/main.cpp
   git commit -m "솔레노이드 모듈 리뷰 반영 - 핀 번호 상수화"
   git push
   ```

   - 같은 브랜치에 푸시하면 열려 있는 PR 에 자동으로 붙습니다. PR 을 새로 열지 않습니다.
   - 푸시가 `rejected` 로 거절되면 9-6 대로 합니다(10장 1번).

8. **머지 후 정리**

   ```bash
   gh pr view <PR번호> --repo embedded-bigshort/smart-safe
   ```

   상태가 MERGED 인지 먼저 확인합니다. 그다음 5-3 의 네 줄로 main 을 최신화하고, 기능 브랜치를 지웁니다.

   ```bash
   git branch -d feature/solenoid
   git push origin --delete feature/solenoid
   ```

   - `git branch -d` 가 «not fully merged» 라며 거절할 수 있습니다. 관리자가 squash(커밋 합치기)나 rebase 방식으로 머지하면 생기는 일입니다. 이때는 **웹에서 PR 이 Merged 인 것을 확인한 뒤에만** `git branch -D feature/solenoid` 로 지웁니다.
   - `git push origin --delete` 가 `remote ref does not exist` 로 끝나면, PR 화면의 «Delete branch» 등으로 이미 지워졌다는 뜻이니 무시합니다.

### 4-2. GitHub Desktop

1. **main 최신화**
   1. 웹에서 내 포크(`https://github.com/<내아이디>/smart-safe`)를 엽니다. 파일 목록 위 **Sync fork** 를 누르고 **Update branch** 를 누릅니다(5-2).
   2. Desktop 에서 위쪽 **Current Branch** 를 `main` 으로 바꿉니다. 그 전에 지금 브랜치의 변경을 커밋해 둡니다(5-1).
   3. **Fetch origin** 을 누른 다음 **Pull origin** 을 누릅니다.
2. **기능 브랜치 만들기**
   1. **Current Branch** → **New Branch** 를 누릅니다.
   2. Name 에 `feature/solenoid` 를 적습니다.
   3. «Create branch based on...» 은 방금 최신화한 `main` 으로 둡니다.
   4. **Create Branch** 를 누릅니다.
3. **빌드 확인**: Desktop 에는 빌드 기능이 없습니다.
   1. **Repository** 메뉴의 «Open in …»(외부 편집기) 항목으로 VS Code 를 엽니다.
   2. 4-3 의 3단계대로 PlatformIO 빌드를 합니다.
4. **커밋**
   1. 왼쪽 **Changes** 목록에서 담을 파일만 체크합니다. 담지 않을 파일은 체크를 풉니다.
   2. 아래 **Summary** 칸에 커밋 첫 줄을 씁니다(8장).
   3. 덧붙일 설명이 있으면 **Description** 칸에 씁니다.
   4. **Commit to feature/solenoid** 를 누릅니다.
5. **푸시**: 처음에는 **Publish branch**, 이후에는 **Push origin** 을 누릅니다.
6. **PR 열기**
   1. **Preview Pull Request** 를 누릅니다. 바로 가려면 옆 드롭다운의 **Create Pull Request** 를 누릅니다.
   2. 미리보기의 «base:» 가 원 저장소의 `main` 인지 확인합니다.
   3. **Create Pull Request** 를 누르면 브라우저가 열립니다.
   4. 웹에서 base repository 가 `embedded-bigshort/smart-safe` 인지 다시 보고, 제목·본문을 쓴 뒤 **Create pull request** 를 누릅니다.
   - base 가 내 포크로 잡혀 있으면 2-3 의 Fork Behavior 가 «To contribute to the parent repository» 인지 확인하세요.
7. **리뷰 반영**: 같은 브랜치에서 고친 뒤 **Commit to feature/solenoid** → **Push origin** 을 누릅니다. 열려 있는 PR 이 자동으로 갱신됩니다.
8. **머지 후 정리**
   1. 웹에서 PR 이 Merged 인지 확인합니다.
   2. 1단계대로 main 을 최신화합니다.
   3. **Current Branch** 에서 기능 브랜치를 고르고 메뉴 **Branch → Delete...** 를 누릅니다.
   4. 내 포크(원격) 브랜치도 지울지 묻는 칸이 있으면 체크합니다.
   5. 그런 칸이 없으면 웹에서 내 포크의 **Branches** 화면으로 가서 그 브랜치를 지웁니다.

### 4-3. VS Code (소스 제어 패널)

소스 제어 보기는 왼쪽 갈래 모양 아이콘입니다(macOS `⌃⇧G` / Windows `Ctrl+Shift+G`).

1. **main 최신화**
   - 쉬운 길:
     1. 웹에서 내 포크의 **Sync fork → Update branch** 를 누릅니다(5-2).
     2. VS Code 왼쪽 아래 상태 표시줄의 브랜치 이름을 눌러 `main` 으로 바꿉니다.
     3. 소스 제어 보기 **…(More Actions) → Pull** 을 누릅니다.
   - upstream 에서 직접 받는 길:
     1. 상태 표시줄의 브랜치 이름을 눌러 `main` 으로 바꿉니다.
     2. **…(More Actions) → Fetch** 를 누르거나, 명령 팔레트에서 **Git: Fetch From All Remotes** 를 실행합니다.
     3. 명령 팔레트에서 **Git: Merge...** 를 실행하고 `upstream/main` 을 고릅니다.
     4. **…(More Actions) → Push** 로 내 포크 main 에도 올립니다.
   - 어느 길이든 `main` 으로 바꾸기 전에 지금 브랜치의 변경을 커밋해 둡니다(5-1).
2. **기능 브랜치 만들기**: 상태 표시줄의 브랜치 이름을 누르고 **Create new branch...** 를 고른 뒤 `feature/solenoid` 를 입력합니다. 명령 팔레트의 **Git: Create Branch...** 도 같습니다.
3. **빌드 확인**: 둘 중 하나로 빌드합니다. 아래 터미널 출력이 `[SUCCESS]` 로 끝나는지 봅니다. PlatformIO 버튼은 `platformio.ini` 가 있는 저장소 최상위 폴더 자체를 열어야(File → Open Folder) 나옵니다.
   - 하단 상태 표시줄의 PlatformIO **✓(Build)** 버튼
   - PlatformIO 사이드바 → Project Tasks → `esp32dev` → General → **Build**
4. **커밋**
   1. 소스 제어 보기에서 담을 파일 옆의 **+(Stage Changes)** 를 누릅니다.
   2. 위쪽 메시지 칸에 커밋 메시지를 씁니다(8장).
   3. **Commit** 을 누릅니다.
   - 담긴 파일 없이 Commit 을 누르면 «전부 담아서 커밋할까» 류의 질문이 뜰 수 있습니다. 그때는 전부 담지 말고 취소한 뒤 파일을 골라 담으세요.
5. **푸시**: **Publish Branch** 를 누릅니다. 이후에는 **Sync Changes** 나 **…(More Actions) → Push** 를 씁니다.
   - 올릴 원격을 물으면 반드시 **origin**(내 포크)을 고릅니다. `upstream` 을 고르면 권한이 없어 실패합니다.
6. **PR 열기**
   1. 푸시 직후 브라우저로 원 저장소나 내 포크 페이지를 엽니다.
   2. 노란 띠의 **Compare & pull request** 를 누릅니다.
   3. 다음을 확인하고 **Create pull request** 를 누릅니다.
      - base repository: `embedded-bigshort/smart-safe`, base: `main`
      - head repository: `<내아이디>/smart-safe`, compare: `feature/solenoid`
   - 노란 띠가 안 보이면 원 저장소의 **Pull requests** 탭 → **New pull request** → «compare across forks» 를 누르고 위 네 칸을 직접 고릅니다.
   - (선택) «GitHub Pull Requests» 확장을 쓰면 VS Code 안에서도 PR 을 열 수 있습니다. 이때도 대상이 `embedded-bigshort/smart-safe` 의 `main` 인지 꼭 확인하세요.
7. **리뷰 반영**: 같은 브랜치에서 고친 뒤 **+ → Commit → Sync Changes**(또는 Push) 를 누릅니다.
8. **머지 후 정리**
   1. 1단계대로 main 을 최신화합니다.
   2. 명령 팔레트에서 **Git: Delete Branch** 를 실행해 `feature/solenoid` 를 지웁니다(로컬).
   3. **…(More Actions)** 의 **Delete Remote Branch** 로 내 포크의 브랜치를 지웁니다.

---

## 5. 포크를 원 저장소와 맞추기 · 충돌 해결

### 5-1. 언제 맞추나

- **새 기능 브랜치를 만들기 직전, 매번.**
- PR 이 오래 열려 있는 동안 main 이 많이 바뀌었을 때도 맞춥니다. PR 화면에 «This branch has conflicts» 가 뜨거나 관리자가 «main 과 충돌» 이라고 알려 오면 그때입니다.
- **주의**: main 으로 바꾸기 전에 지금 브랜치의 변경을 커밋합니다. 커밋하지 않은 변경이 있으면 `git switch main` 이 «would be overwritten by checkout» 으로 막힐 수 있습니다. 막히면 `git stash` 로 잠시 치워 두고, 원래 브랜치로 돌아와서 `git stash pop` 합니다. GitHub Desktop 은 이때 변경을 치워 둘지(stash) 묻습니다.

### 5-2. 웹 «Sync fork» 버튼 (가장 쉬움)

1. 내 포크 페이지(`https://github.com/<내아이디>/smart-safe`)를 엽니다.
2. 파일 목록 위의 **Sync fork** 드롭다운을 누릅니다.
3. 원 저장소에서 들어올 커밋 내용을 확인하고 **Update branch** 를 누릅니다.
   - 드롭다운에 «Discard … commits» 버튼이 같이 보이면 **누르지 말고** 9-2 로 갑니다. 누르면 내 포크 main 에 있던 커밋이 사라집니다.
4. 로컬 main 도 받아옵니다.
   - 터미널: `git switch main` → `git pull`
   - Desktop: **Fetch origin** → **Pull origin**
   - VS Code: **…(More Actions) → Pull**

- 이때 충돌이 있으면, 깃허브가 충돌을 풀 PR 을 만들라고 안내합니다. 이건 **내 포크 main 에 내 커밋이 들어가 있다는 뜻**입니다(9-2). main 에서 작업하지 않았다면 Sync fork 에서 충돌은 나지 않습니다.
- 같은 일을 터미널에서 하려면 `gh repo sync <내아이디>/smart-safe` 를 씁니다. 충돌이 있으면 동기화하지 못하고 멈춥니다. 이때 `--force` 는 **쓰지 않습니다**. 내 포크 main 을 원 저장소로 덮어써서 거기 있던 커밋이 사라집니다.

### 5-3. 터미널: `git fetch upstream` + merge

```bash
git switch main
git fetch upstream
git merge --ff-only upstream/main
git push origin main
```

- 5-1 의 주의대로, 실행 전에 지금 브랜치의 변경을 커밋해 둡니다.
- `--ff-only` 는 «내 main 에 원 저장소에 없는 커밋이 섞여 있으면 멈춰라»는 안전장치입니다. 멈추면 9-2 를 보세요.
- `git push origin main` 은 깃허브의 내 포크 main 도 같이 맞춰 둡니다.

### 5-4. 작업 중인 기능 브랜치에 최신 main 넣기 — merge(권장) 또는 rebase

먼저 5-2 나 5-3 으로 로컬 main 을 최신으로 만듭니다.

**merge (초보 권장 — 강제 푸시가 필요 없음)**

```bash
git switch feature/solenoid
git merge main -m "main 최신 반영 - feature/solenoid 에 합침"
pio run
git push
```

- `-m` 을 빼면 병합 커밋 메시지를 쓰는 편집기가 열립니다. 검은 편집기 화면(vim)이 뜨면 `Esc` → `:wq` → Enter 로 저장하고 닫습니다.
- GitHub Desktop: 기능 브랜치에서 **Branch → Merge into current branch…** → `main` 을 고른 뒤 **Push origin** 을 누릅니다.
- VS Code: 기능 브랜치에서 명령 팔레트 → **Git: Merge...** → `main` 을 고른 뒤 **Sync Changes**(또는 Push)를 누릅니다.
- 어느 도구든 합친 뒤 빌드를 다시 확인합니다. 충돌이 나면 5-5 로 갑니다.

**rebase (익숙한 사람만)**

```bash
git switch feature/solenoid
git rebase main
pio run
git push --force-with-lease
```

- rebase 는 커밋을 새로 만들기 때문에 강제 푸시가 필요합니다. 강제 푸시를 해도 되는 조건은 10장 1번입니다.
- 헷갈리면 무조건 merge 입니다.

### 5-5. 충돌이 났을 때 해결 순서

1. **멈추고 상태 보기**: `git status` 를 칩니다. «both modified» 로 나오는 파일이 충돌 파일입니다.
2. **충돌 표시 찾기**: 파일을 열면 아래 같은 표시가 있습니다.

   ```text
   <<<<<<< HEAD
   내 브랜치 쪽 코드
   =======
   들어오는 쪽(main) 코드
   >>>>>>> main
   ```

   위 그림은 merge 중일 때입니다. rebase 중에는 위아래가 반대(`HEAD` 쪽이 main, 아래쪽이 내 커밋)입니다.

3. **고치기**: 무엇을 남길지 정하고 `<<<<<<<`·`=======`·`>>>>>>>` 줄을 **모두 지운 뒤** 올바른 코드만 남깁니다. 남의 코드를 지워야 할 것 같으면 그 코드를 쓴 사람에게 먼저 묻습니다.
   - VS Code: 충돌 위에 뜨는 **Accept Current Change**·**Accept Incoming Change**·**Accept Both Changes**(둘 다)를 누릅니다. 또는 **Resolve in Merge Editor** 로 연 다음, 다 고쳤으면 **Complete Merge** 를 누릅니다.
     - merge 중에는 Current = 내 브랜치, Incoming = main 입니다. rebase 중에는 반대입니다.
   - GitHub Desktop: 충돌 파일이 표시되면 VS Code 같은 편집기로 열어 위와 같이 고칩니다.
4. **빌드 확인**: `pio run` 이 `[SUCCESS]` 여야 합니다. 충돌을 «글자상» 풀어도 코드가 깨질 수 있습니다.
5. **담기**: `git add <파일>` 을 실행합니다(VS Code 는 **+ Stage Changes**).
6. **마무리**
   - merge 중이었으면: `git commit -m "main 최신 반영 - 솔레노이드 브랜치 충돌 정리"`
   - rebase 중이었으면: `git rebase --continue` (편집기가 뜨면 5-4 처럼 `Esc` → `:wq` → Enter)
7. **푸시**: merge 는 `git push`, rebase 는 `git push --force-with-lease` 입니다(10장 1번 조건).

- **되돌리고 싶으면**: `git merge --abort` 나 `git rebase --abort` 를 칩니다. 시작 전 상태로 돌아갑니다.
- 혼자 풀기 어려우면 거기서 멈추고 PR 댓글이나 팀 채팅으로 도움을 요청하세요. 억지로 푼 충돌이 가장 위험합니다.

---

## 6. PR 작성법

### 6-1. 제목

커밋 첫 줄과 같은 꼴 **«[대상] [작업 요약] - [세부]»** 으로 씁니다(8장).

- 예: `솔레노이드 모듈 구현 - 통전 2.5초 자동 차단·잠김 상태 출력`

### 6-2. 본문 양식

원 저장소에 PR 템플릿(`.github/pull_request_template.md`)이 있어서, PR 을 열면 본문 칸이 아래 양식으로 **자동으로 채워집니다**. 빈칸만 채우면 됩니다. 본문이 비어 있으면(템플릿이 아직 main 에 안 들어갔을 때) 아래를 복사해 붙이세요. `리뷰 요청: @devhwaseop` 줄은 지우지 마세요(7장).

~~~markdown
리뷰 요청: @devhwaseop

## 무엇을 바꿨나요

- (바꾼 파일·함수·동작을 한두 줄씩)

## 왜 바꿨나요

- (어떤 문제를 풀려고, 또는 어떤 요구사항 때문에)

## 어떻게 확인했나요

- [ ] `pio run` 빌드 성공 (경고가 있으면 아래에 붙여 주세요)
- [ ] 시리얼 가상 테스트 또는 실제 부품으로 동작 확인 (무엇을 눌렀고 무엇이 나왔는지)
- [ ] `.env`·비밀번호·토큰 같은 비밀값을 커밋하지 않았음

```text
(빌드·시리얼 출력 중 중요한 줄 — RAM·Flash 사용량과 [SUCCESS] 줄 등)
```

## 같이 봐 주세요 (선택)

- (특히 봐 줬으면 하는 곳 · 관련 PR·이슈 #번호)
~~~

- **확인하지 않은 것을 «확인했다»고 쓰지 않습니다.** 실기 시험을 못 했으면 못 했다고 적는 게 리뷰에 더 도움이 됩니다.

### 6-3. 작은 PR 로 나누기 (팀 약속)

- **한 PR = 한 가지 목적**입니다. 모듈 하나, 버그 하나, 문서 하나.
- 기능 구현과 «서식 정리·파일 이동·이름 바꾸기»를 한 PR 에 섞지 않습니다. 섞으면 진짜 바뀐 곳이 묻힙니다.
- 큰 기능은 단계로 나눠 PR 을 여러 개 냅니다. 예: ① 핀 정의·초기화 → ② 동작 로직 → ③ 상태 보고(MQTT).
- 바뀐 줄이 수백 줄을 넘기면, 나눌 수 있는지 먼저 봅니다.
- 다른 사람 PR 이 먼저 머지돼야 하는 경우엔 본문에 «#번호 머지 후에 봐 주세요» 라고 적습니다.

### 6-4. PR 을 열 때 화면에서 고르는 것

- **초안(Draft) PR 은 쓰지 않습니다.** 역할표상 «초안을 리뷰 준비 상태로 바꾸기»가 쓰기 권한부터라, 읽기 권한에서는 초안을 리뷰 준비로 못 바꿀 수 있습니다. 다 된 다음 일반 PR 로 엽니다.
- **«Allow edits from maintainers»** 체크박스가 보이면 켜 둡니다. 포크에 워크플로가 있으면 이름이 «Allow edits and access to secrets by maintainers» 로 바뀝니다.
  - 내 포크에는 Secrets 를 등록한 적이 없으니 이 이름이어도 켜도 됩니다.
  - 켜 두면 관리자가 작은 수정을 내 PR 브랜치에 직접 넣어 줄 수 있습니다.
  - 그 경우 내 PC 브랜치가 뒤처질 수 있으니 **푸시 전에 `git pull --no-edit`** 하는 습관을 들입니다.
  - 이 저장소처럼 private 포크에서 이 체크박스가 보이는지는 아직 확인 전입니다. 안 보이면 그냥 넘어가면 됩니다.

---

## 7. 리뷰어 지정 — 무엇이 자동이고 무엇을 해야 하나

### 7-1. 사실부터

- **팀원(읽기 권한)은 PR 오른쪽의 Reviewers·Assignees 를 직접 바꿀 수 없습니다.** GitHub 역할표상 리뷰 요청과 담당자 지정은 읽기 권한으로 할 수 없습니다. Reviewers 옆 톱니바퀴가 없거나 눌러도 바뀌지 않는 것은 **정상**입니다.
- **GitHub 의 기본 자동 지정 기능(CODEOWNERS, 팀 자동 배정)은 이 저장소에서 쓸 수 없습니다.** GitHub Free 조직의 private 저장소는 이 기능의 제공 대상이 아닙니다.
- 그래서 자동 지정은 원 저장소의 Actions 워크플로 **`.github/workflows/auto-request-review.yml`** 이 맡습니다. PR 이 열리면(또는 다시 열리면) `devhwaseop` 을 **담당자(Assignees)와 리뷰어(Reviewers)** 로 겁니다. 팀원이 할 일은 없습니다.
  - 이 워크플로는 관리자가 main 에 넣은 **뒤부터** 동작합니다. 그 전에 연 PR 은 아래 7-2 대로 멘션으로 알립니다.
  - private 저장소라 포크 PR 에서 워크플로가 실제로 도는지는 첫 PR 로 확인합니다. 안 돌면 PR 오른쪽이 비어 있는 채로 남습니다 — 그래도 아래 멘션으로 알림은 갑니다.
  - 이 저장소는 리뷰어를 한 명만 걸 수 있습니다(GitHub Free 조직 private 저장소 제약). 리뷰어는 `devhwaseop` 한 명입니다.

### 7-2. 팀원이 매번 할 일 (자동 지정이 되든 안 되든)

1. PR 본문 맨 위 «리뷰 요청: **`@devhwaseop`**» 줄을 남깁니다(6-2 양식·템플릿에 이미 들어 있습니다). 멘션하면 관리자에게 알림이 갑니다.
   - HTML 주석(`<!-- -->`) 안에 넣으면 알림이 안 갈 수 있습니다. 주석 밖에 쓰세요.
2. PR 을 연 뒤 오른쪽을 봅니다.

| PR 오른쪽에 보이는 것 | 뜻 | 할 일 |
|---|---|---|
| Reviewers(또는 Assignees)에 `devhwaseop` | 자동 지정 장치가 동작했거나 관리자가 직접 지정함 | 없음. 기다리면 됩니다 |
| Reviewers 가 비어 있음 | 자동 지정 장치가 아직 없거나, 포크 PR 에서 돌지 않음 | 본문에 `@devhwaseop` 가 있는지 확인. 없으면 댓글로 «@devhwaseop 리뷰 부탁드립니다» |
| 톱니바퀴가 없음·눌러도 안 바뀜 | 읽기 권한이라 정상 | 없음 |

3. **리뷰를 반영해 푸시한 뒤**에는 댓글로 «반영했습니다 @devhwaseop» 을 남깁니다. «Re-request review» 버튼은 권한상 안 될 수 있으니 댓글 멘션으로 알립니다.

---

## 8. 커밋 메시지 규칙

### 8-1. 규칙 (이 프로젝트 약속)

1. **영문 접두사를 쓰지 않습니다**: `feat:`·`fix:`·`chore:` 등.
2. **한글 위주로 씁니다.** 고유명사와 약자만 영어로 둡니다(ESP32, OTA, MQTT, HMAC, PlatformIO 등).
3. 첫 줄은 **«[대상] [작업 요약] - [세부]»** 꼴로 씁니다.
4. 여러 개를 나열할 때는 **가운뎃점(·)** 으로 잇습니다.
5. 첫 줄은 한 줄로 끝냅니다. 더 설명할 게 있으면 본문을 따로 씁니다.
   - 터미널: `git commit -m "첫 줄" -m "본문"`
   - Desktop: Description 칸
6. 한 커밋에는 한 가지 변경만 담습니다.
7. git 이 자동으로 만드는 첫 줄(`Merge branch …`, `Revert "…"`)은 고치지 않아도 됩니다. 직접 쓰는 `-m` 메시지는 위 규칙을 따릅니다. 그래서 직접 병합할 때는 5-4 처럼 `-m` 을 줍니다.

### 8-2. 예시

아래 «좋음» 칸의 세부 수치는 꼴을 보이기 위한 예시입니다.

| 좋음 | 나쁨 | 왜 나쁜가 |
|---|---|---|
| `솔레노이드 모듈 구현 - 통전 2.5초 자동 차단·잠김 상태 출력` | `feat: add solenoid module` | 영문 접두사·영어 문장 |
| `도어센서 입력 수정 - 채터링 디바운스 추가` | `fix door sensor` | 영어 문장, 무엇을 고쳤는지 없음 |
| `부저 경고음 추가 - 인증 3회 실패 시 반복 울림` | `수정` | 대상·내용이 하나도 안 보임 |
| `ESP32 OTA 업로드 설정 정리 - 업로드 포트·속도 값 통일` | `OTA, 설정, 문서 수정함` | 꼴을 안 지킴, 나열을 쉼표로 함 |

---

## 9. 자주 하는 실수와 해결

### 9-1. 원 저장소를 클론해 버렸다 (푸시하면 403)

- **증상**: `git push` 하면 `Permission to embedded-bigshort/smart-safe.git denied` 와 `403` 이 섞인 오류가 납니다.
- **원인**: `origin` 이 내 포크가 아니라 원 저장소를 가리키고 있습니다. 읽기 권한이라 푸시가 거절됩니다.
- **해결** (작업한 내용은 그대로 살립니다):
  1. 포크가 아직 없으면 2-2 로 먼저 만듭니다.
  2. 그 저장소 폴더의 터미널에서 아래를 실행해 원격 이름을 바로잡습니다. Desktop·VS Code 사용자도 2-4 처럼 터미널을 열어서 하면 됩니다.

     ```bash
     git remote -v
     git remote rename origin upstream
     git remote add origin https://github.com/<내아이디>/smart-safe.git
     git fetch origin
     git branch --show-current
     ```

  3. 마지막 줄이 지금 브랜치 이름을 보여 줍니다. `main` 이면 9-2 (a)·(b) 로 기능 브랜치를 먼저 만듭니다.
  4. 그 기능 브랜치 이름으로 푸시합니다. 예: `git push -u origin feature/solenoid`
  5. `git remote -v` 가 2-3 의 네 줄과 같아졌는지 확인합니다.

### 9-2. main 에서 바로 작업했다

- **(a) 아직 커밋 전이면** — 고친 내용이 새 브랜치로 그대로 따라옵니다.

  ```bash
  git switch -c feature/solenoid
  ```

- **(b) main 에 커밋했지만 푸시 전이면**

  ```bash
  git status
  git branch feature/solenoid
  git fetch upstream
  git reset --hard upstream/main
  git switch feature/solenoid
  ```

  - 순서대로 하는 일은 이렇습니다.
    1. `git status`: 커밋 안 한 변경이 없는지 확인합니다.
    2. `git branch feature/solenoid`: 지금 커밋들을 새 브랜치에 붙잡아 둡니다.
    3. `git fetch upstream`, `git reset --hard upstream/main`: 로컬 main 을 원 저장소와 똑같이 되돌립니다.
    4. `git switch feature/solenoid`: 작업 브랜치로 옮겨 이어서 작업합니다.
  - ⚠ `git reset --hard` 는 **커밋 안 한 변경을 지웁니다.** 반드시 `git status` 가 깨끗하고, `git branch` 로 브랜치를 먼저 만든 뒤에 실행하세요.

- **(c) 내 포크 main 에까지 푸시했으면**: (b) 를 한 뒤 `git push --force-with-lease origin main` 으로 내 포크 main 을 원 저장소와 맞춥니다.
  - 이 문서에서 허용하는 몇 안 되는 강제 푸시입니다. 대상은 **내 포크의 main** 뿐입니다(원 저장소에는 어차피 푸시할 수 없습니다).
  - 자신 없으면 하지 말고 관리자에게 물어보세요.

### 9-3. 포크가 오래돼 충돌이 난다

- **증상**: PR 에 «This branch has conflicts that must be resolved» 가 뜹니다. 또는 `git merge` 중 충돌이 납니다.
- **해결**: 5-4(최신 main 넣기)와 5-5(충돌 해결 순서)를 따릅니다.
- **예방**:
  - 새 브랜치를 만들기 전에는 **항상** main 을 최신화합니다(5-1).
  - PR 은 작게, 빨리 냅니다(6-3).

### 9-4. 비밀값(.env·비밀번호·토큰)을 커밋했다

먼저 알아 둘 것이 있습니다.
- `.gitignore` 에 `.env` 가 이미 들어 있습니다.
- 실제 값이 든 `cloud/.env` 는 커밋되지 않습니다. env 파일 가운데 저장소에 있는 것은 값이 빠진 양식 `cloud/.env.example` 하나뿐입니다.
- **주의**: 지금 저장소에는 예전부터 코드에 박힌 값(`platformio.ini` 의 OTA 비밀번호 등)이 있습니다. 이 방식을 본떠 새 비밀값을 코드에 적지 마세요.
- 새 비밀값이 필요하면 `.env.example` 에는 **이름만** 추가합니다. 값은 관리자에게 따로 받습니다.
- 코드나 설정 파일(`.cpp`·`.ini`·`.py` 등)에 비밀번호·키를 새로 적어야 할 것 같으면, 먼저 관리자와 상의하세요.

- **(a) 아직 푸시 전이고, 비밀값이 마지막 커밋에 들어갔으면** — 두 경우로 나뉩니다.
  - `git reset --soft HEAD~1` 은 마지막 커밋만 취소합니다. 고친 내용은 그대로 남습니다.
  - 비밀값이 마지막 커밋보다 앞의 커밋에 들어갔으면 이 방법이 안 됩니다. 관리자에게 물으세요.

  **(가) 파일 전체가 비밀값인 경우(`.env` 등)**

  ```bash
  git reset --soft HEAD~1
  git rm --cached <비밀값이 든 파일>
  git status
  ```

  - `git rm --cached` 는 깃 추적에서만 빼고, 파일은 PC 에 남깁니다.
  - `git status` 에서 그 파일이 커밋 대상에서 빠졌는지, `.gitignore` 에 걸려 다시 담기지 않는지 확인합니다. `.gitignore` 에 새 항목이 필요하면 그것도 PR 로 냅니다.
  - 확인했으면 `git commit -m "<원래 커밋 메시지>"` 로 다시 커밋합니다.

  **(나) 코드 안의 한 줄인 경우(`src/main.cpp` 등)**

  ```bash
  git reset --soft HEAD~1
  ```

  - 편집기로 그 파일을 열어 비밀값 줄을 지웁니다.
  - 그다음 `git add <그 파일>` → `git commit -m "<원래 커밋 메시지>"` 로 다시 커밋합니다.
  - 이때 `git rm --cached` 는 **쓰지 않습니다.** 쓰면 다음 커밋에서 그 소스 파일이 저장소에서 지워집니다.

- **(b) 이미 푸시했으면 (내 포크든 PR 이든)**
  1. **바로 관리자에게 알립니다.** 그 비밀번호·키는 바꿔야 합니다.
  2. 다음 커밋으로 지워도 **깃 이력에는 남습니다.** 직접 이력을 고치거나 강제 푸시를 시도하지 말고 관리자 안내를 따르세요.

### 9-5. 빌드를 안 해 보고 PR 을 열었다

- **증상**: 관리자가 받아서 빌드하면 실패하고, 리뷰가 늦어집니다.
- **해결**: 지금이라도 `pio run` 으로 빌드합니다. 실패하면 고쳐서 같은 브랜치에 푸시하고, 결과를 PR 본문 «빌드 결과» 에 붙입니다. 규칙은 10장 5번입니다.

### 9-6. 푸시가 rejected 로 거절된다

- **증상**: `! [rejected] … (fetch first)` 나 `non-fast-forward` 가 뜹니다.
- **원인**: 원격 브랜치에 내 PC 에 없는 커밋이 있습니다. 관리자가 내 PR 브랜치를 직접 고쳤거나, 다른 PC 에서 푸시한 경우입니다.
- **해결**: `git pull --no-edit` 로 받아 합친 뒤(충돌 나면 5-5) `git push` 합니다(10장 1번).
  - «Need to specify how to reconcile divergent branches» 로 멈추면 2-4 의 `pull.rebase false` 줄을 먼저 실행합니다.

### 9-7. 푸시가 GH007 로 거절된다 (이메일 비공개)

- **증상**: 푸시하면 `GH007: Your push would publish a private email address` 가 뜹니다.
- **원인**: 깃허브 계정에 «Keep my email addresses private» 와 «Block command line pushes that expose my email» 이 켜져 있는데, 커밋을 실제 메일 주소로 만들었습니다.
- **해결**:
  1. 2-4 의 이메일을 `…@users.noreply.github.com` 주소로 바꿉니다.

     ```bash
     git config --local user.email "<내 noreply 주소>"
     git commit --amend --reset-author --no-edit
     ```

  2. 다시 푸시합니다. 처음 올리는 브랜치였으면 4-1 의 5단계처럼 `git push -u origin <브랜치 이름>` 입니다.
  3. `git commit --amend --reset-author --no-edit` 는 **마지막 커밋 1개만** 새 이메일로 고칩니다. 실제 주소로 만든 커밋이 여러 개면 관리자에게 물어보세요.

---

## 10. 하면 안 되는 것

1. **강제 푸시(`--force`)로 남의 커밋을 덮기**
   - 원 저장소에는 권한상 불가능합니다.
   - 하지만 관리자가 내 PR 브랜치에 넣은 커밋이나 함께 쓰는 브랜치는 내 `--force` 한 번으로 사라질 수 있습니다.
   - 푸시가 거절되면 `git pull --no-edit` 이 먼저입니다(9-6).
   - 예외는 **내 포크의, 내 커밋만 있는 내 브랜치**에 `--force-with-lease` 를 쓰는 경우뿐입니다(5-4 rebase, 9-2 (c)).
   - 관리자가 그 브랜치에 커밋을 넣었을 수 있으면(6-4 «Allow edits from maintainers») rebase·강제 푸시 대신 merge 를 씁니다.
2. **`.env`·비밀번호·토큰·키를 커밋하기**
   - 한 번 푸시하면 이력에 남아 지우기 어렵고, 키를 바꿔야 합니다(9-4).
3. **남의 PR 을 승인 없이 머지해 달라고 요청하기**: 머지 판단은 관리자가 합니다. 리뷰가 끝나기 전에 머지를 재촉하지 않습니다.
4. **main 에 직접 커밋하기 · 남의 포크나 브랜치에 허락 없이 푸시하기**
5. **빌드가 실패한 상태로 PR 열기 · 남의 코드 대량 서식 변경을 내 PR 에 섞기**
   - PR 전과 리뷰 반영 커밋 뒤마다 `pio run` 이 `[SUCCESS]` 여야 하고, 그 결과를 본문 «빌드 결과» 에 붙입니다.
   - 이 저장소에는 PR 때 자동으로 빌드해 주는 장치(CI)가 없습니다(2026-11-12 기준). 각자 `pio run` 으로 확인하는 것이 유일한 검사입니다.

---

## 11. 참고한 공식 문서

GitHub (2026-11-12 조회)

- 포크의 권한·가시성 (private 포크, 권한 회수 시 삭제, 소유자 열람): https://docs.github.com/en/pull-requests/reference/forks
- 저장소 포크하기: https://docs.github.com/en/pull-requests/how-tos/work-with-forks/fork-a-repo
- 포크 동기화 (Sync fork, `git fetch upstream`, `gh repo sync`): https://docs.github.com/en/pull-requests/how-tos/work-with-forks/syncing-a-fork
- 포크에서 PR 만들기: https://docs.github.com/en/pull-requests/how-tos/create-pull-requests/creating-a-pull-request-from-a-fork
- 관리자의 PR 브랜치 편집 허용 (Allow edits from maintainers): https://docs.github.com/en/pull-requests/how-tos/work-with-forks/allowing-changes-to-a-pull-request-branch-created-from-a-fork
- 리뷰 요청하기: https://docs.github.com/en/pull-requests/how-tos/create-pull-requests/requesting-a-pull-request-review
- 조직 저장소 역할(Read·Triage·Write 가 할 수 있는 일): https://docs.github.com/en/organizations/managing-user-access-to-your-organizations-repositories/managing-repository-roles/repository-roles-for-an-organization
- 코드 오너(CODEOWNERS) 제공 범위: https://docs.github.com/en/repositories/managing-your-repositorys-settings-and-features/customizing-your-repository/about-code-owners
- 요금제별 기능: https://docs.github.com/en/get-started/learning-about-github/githubs-plans
- 커밋 이메일 설정: https://docs.github.com/en/account-and-profile/how-tos/email-preferences/setting-your-commit-email-address
- 알림 설정(멘션·Watch): https://docs.github.com/en/subscriptions-and-notifications/get-started/configuring-notifications

GitHub Desktop

- 클론·포크 동작(How are you planning to use this fork?): https://docs.github.com/en/desktop/adding-and-cloning-repositories/cloning-and-forking-repositories-from-github-desktop
- 브랜치 관리: https://docs.github.com/en/desktop/making-changes-in-a-branch/managing-branches-in-github-desktop
- 커밋하기: https://docs.github.com/en/desktop/making-changes-in-a-branch/committing-and-reviewing-changes-to-your-project-in-github-desktop
- 브랜치 동기화(Fetch·Pull·Push origin): https://docs.github.com/en/desktop/working-with-your-remote-repository-on-github-or-github-enterprise/syncing-your-branch-in-github-desktop
- Desktop 에서 PR 만들기: https://docs.github.com/en/desktop/working-with-your-remote-repository-on-github-or-github-enterprise/creating-an-issue-or-pull-request-from-github-desktop

GitHub CLI

- `gh repo fork`: https://cli.github.com/manual/gh_repo_fork
- `gh repo sync`: https://cli.github.com/manual/gh_repo_sync
- `gh pr create`: https://cli.github.com/manual/gh_pr_create

VS Code

- 저장소·원격(Clone, Add Remote, Fetch, Publish Branch): https://code.visualstudio.com/docs/sourcecontrol/repos-remotes
- 브랜치(Create Branch, Merge, Delete Branch): https://code.visualstudio.com/docs/sourcecontrol/branches-worktrees
- 충돌 해결(Accept Current/Incoming/Both, Merge Editor): https://code.visualstudio.com/docs/sourcecontrol/merge-conflicts

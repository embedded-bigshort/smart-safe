# 포크 → PR 기여 안내 (smart-safe)

> **요약**: 팀원은 `embedded-bigshort/smart-safe` 를 자기 깃허브 계정으로 **포크**해서 작업하고, 변경은 **PR(풀 리퀘스트)** 로만 보냅니다. main 머지는 관리자 `devhwaseop` 만 합니다.
> 처음 한 번 2장을 따라 준비하고, 그다음부터는 매번 3장 흐름을 **4장 VS Code** 로 따라 하면 됩니다.
>
> **이 문서는 VS Code 한 가지로 안내합니다.** PlatformIO 빌드도 VS Code 에서 하니 도구를 더 깔지 않아도 됩니다. 터미널이나 GitHub Desktop 이 편하면 4-9 «(선택) 터미널과 GitHub Desktop» 절([바로가기](#4-9-선택-터미널과-github-desktop))에 링크를 뒀습니다.

## 목차

1. [왜 포크 방식인가](#1-왜-포크-방식인가)
2. [처음 한 번 준비](#2-처음-한-번-준비)
3. [매번 작업 흐름 — 한눈에](#3-매번-작업-흐름--한눈에)
4. [VS Code 로 따라 하기](#4-vs-code-로-따라-하기)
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

1. **VS Code** — https://code.visualstudio.com
2. **PlatformIO IDE 확장** — 빌드에 필요합니다. 설치법은 [개발 환경 만들기](platformio-setup-guide.md#1-2-vs-code-와-확장).
3. **Git**
   - macOS: 터미널에서 `git --version` 을 치면, 없을 때 설치 안내가 뜹니다.
   - Windows: Git for Windows 를 설치합니다(https://git-scm.com).

VS Code 하나로 클론·커밋·푸시·빌드가 다 됩니다. 다른 도구는 4-9 «(선택) 터미널과 GitHub Desktop» 절([바로가기](#4-9-선택-터미널과-github-desktop))을 보세요.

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

![빈 VS Code 창에서 소스 제어 → 리포지토리 복제 → 내 포크 주소 입력](images/23-clone.png)

1. VS Code 에서 **파일 → 새 창** 으로 빈 창을 열고, 왼쪽 **소스 제어** 아이콘을 누릅니다.
2. **리포지토리 복제** 를 누릅니다.
3. 위에 뜬 입력칸에 **내 포크 주소**를 붙여 넣고 Enter 를 누릅니다. 원 저장소 주소가 아닙니다.

   ```text
   https://github.com/<내아이디>/smart-safe.git
   ```

4. 저장할 폴더를 고르고 **열기**를 누릅니다. 깃허브 로그인 창이 뜨면 허용합니다.
5. **upstream 원격을 추가합니다.** 소스 제어 보기의 **…(More Actions) → Remotes → Add Remote**(또는 명령 팔레트의 **Git: Add Remote**)를 누릅니다.
   - 주소: `https://github.com/embedded-bigshort/smart-safe.git`
   - 이름을 물으면: `upstream`

> **upstream 을 왜 붙이나**: `origin` 은 내 포크, `upstream` 은 원 저장소입니다. 최신화(5장 «포크를 원 저장소와 맞추기»)와 9장 «자주 하는 실수와 해결»의 복구가 `upstream` 을 씁니다.

### 2-4. 커밋 이름·이메일과 pull 방식을 «이 저장소에만» 설정

VS Code 에서 **Terminal → New Terminal** 로 터미널을 열고 실행합니다. 이 단계만 터미널을 씁니다.

```bash
git config --local user.name "본인 이름"
git config --local user.email "깃허브에 등록한 이메일"
git config --local pull.rebase false
git config --local --get user.name
git config --local --get user.email
```

- `--local` 은 **이 저장소에만** 적용된다는 뜻입니다. 다른 저장소나 PC 전체 설정은 바뀌지 않습니다.
- `pull.rebase false` 는 `git pull` 이 갈라진 이력을 만나면 합치는(merge) 방식으로 받으라는 설정입니다. 이게 없으면 9-6 «푸시가 rejected 로 거절된다» 같은 상황에서 `git pull` 이 «Need to specify how to reconcile divergent branches» 로 멈춥니다.
- 이메일은 깃허브 계정에 등록된 주소여야 커밋이 내 계정으로 연결됩니다. 등록 주소는 프로필 사진 → **Settings** → 사이드바 «Access» 의 **Emails** 에서 볼 수 있습니다.
- 실제 메일 주소를 감추고 싶으면, 같은 화면에서 «Keep my email addresses private» 를 켭니다. 그리고 거기 보이는 `…@users.noreply.github.com` 꼴의 주소를 쓰면 됩니다. 이걸 켰는데 실제 주소로 커밋하면 푸시가 거절될 수 있습니다(9-7 «푸시가 GH007 로 거절된다»).

### 2-5. 준비가 끝났는지 확인

1. `git remote -v` 에 `origin`(내 포크)과 `upstream`(원 저장소)이 둘 다 보여야 합니다. 어느 도구를 쓰든 같습니다.
2. 처음 빌드를 한 번 해서 `[SUCCESS]` 가 나오는지 봅니다(4-3 «빌드 확인»). 첫 빌드는 라이브러리를 내려받느라 오래 걸립니다.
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
3. PlatformIO 빌드 확인(10장 «하면 안 되는 것» 5번이 PR 전 빌드를 요구합니다)
4. 커밋(8장 «커밋 메시지 규칙»)
5. 내 포크(`origin`)로 푸시
6. 원 저장소 `main` 으로 PR 열기(6장 «PR 작성법»)
7. 리뷰 반영 — 같은 브랜치에 추가 푸시
8. 머지 후 정리

> **규칙**: main 에는 절대 직접 커밋하지 않습니다. 한 브랜치에는 한 작업만 담고, 그 작업 하나를 PR 한 개로 냅니다.

---

## 4. VS Code 로 따라 하기

**매번 도는 흐름입니다.** 번호는 3장 그림의 1~8 과 같습니다.

소스 제어 보기는 왼쪽 **갈래 모양 아이콘**입니다(macOS `⌃⇧G` / Windows `Ctrl+Shift+G`). 브랜치 이름은 **창 왼쪽 아래 상태 표시줄**에 있습니다.

![① 소스 제어 보기 ② 왼쪽 아래 브랜치 이름](images/40-overview.png)

### 4-1. main 최신화

1. 웹에서 내 포크(`https://github.com/<내아이디>/smart-safe`)를 열고 파일 목록 위 **Sync fork → Update branch** 를 누릅니다(5-2 «웹 Sync fork 버튼»).
2. VS Code **왼쪽 아래 브랜치 이름**을 눌러 `main` 으로 바꿉니다.
3. 소스 제어 보기 **…(More Actions) → Pull**.

> ⚠ 브랜치를 바꾸기 **전에** 지금 브랜치의 변경을 커밋해 두세요. 안 하면 바꾸기가 막힙니다(5-1 «언제 맞추나»).

### 4-2. 기능 브랜치 만들기

![① 왼쪽 아래 브랜치 이름 → ② 새 분기 만들기...](images/42-branch.png)

**왼쪽 아래 브랜치 이름**을 누르고, 위에 뜬 목록에서 **새 분기 만들기...** 를 고른 뒤 이름을 적고 Enter. 예: `feature/solenoid`

### 4-3. 빌드 확인

하단 상태 표시줄의 PlatformIO **✓(Build)** 버튼을 누릅니다. 아래 터미널이 **`[SUCCESS]`** 로 끝나야 합니다.

- PlatformIO 사이드바 → Project Tasks → `esp32dev` → General → **Build** 도 같습니다.
- ✓ 버튼이 안 보이면 `platformio.ini` 가 있는 **저장소 최상위 폴더**를 열지 않은 것입니다(File → Open Folder).
- 빌드가 막히면 [개발 환경 만들기 7장](platformio-setup-guide.md#7-막힐-때).

### 4-4. 커밋

아래 움직이는 그림이 4-4 커밋과 4-5 푸시를 이어서 보여 줍니다(①~④, 16초마다 반복).

![① 파일 담기 ② 메시지 쓰기 ③ 커밋 ④ 게시 Branch 로 푸시](images/44-commit-push.gif)

1. 바꾼 파일에 마우스를 올리면 옆에 **＋** 가 나타납니다. 눌러서 담습니다. **바꾼 파일만 고릅니다.**
2. 위쪽 메시지 칸에 커밋 메시지를 씁니다(8장 «커밋 메시지 규칙»).
3. **커밋** 버튼을 누릅니다.

> 담긴 파일 없이 커밋을 누르면 «전부 담아서 커밋할까» 류의 질문이 뜹니다. **전부 담지 말고 취소**한 뒤 파일을 골라 담으세요. 비밀값이나 빌드 찌꺼기가 섞여 들어갑니다.

### 4-5. 내 포크로 푸시

처음 푸시하는 브랜치는 커밋 버튼 자리에 뜨는 **게시 Branch** 를 누릅니다(위 그림 ④). 두 번째 푸시부터는 **왼쪽 아래 브랜치 이름 옆 동기화 아이콘(🔄)** 을 누릅니다.

> ⚠ 올릴 원격을 물으면 반드시 **`origin`**(내 포크)을 고릅니다. `upstream` 을 고르면 권한이 없어 실패합니다.

### 4-6. PR 열기 (브라우저)

푸시까지 끝났으면 브라우저에서 PR 을 엽니다. 순서는 GitHub 공식 안내 [포크에서 끌어오기 요청 만들기](https://docs.github.com/ko/pull-requests/how-tos/create-pull-requests/creating-a-pull-request-from-a-fork) 를 따릅니다. GitHub 화면은 영어라 버튼 이름도 영어로 적습니다.

1. **원 저장소** 페이지를 엽니다 — `https://github.com/embedded-bigshort/smart-safe`
2. 파일 목록 위 **노란 배너**에서 **Compare & pull request** 를 누릅니다. 배너에는 방금 푸시한 브랜치 이름이 보입니다.
   - 배너가 없으면 **Pull requests** 탭 → **New pull request** 를 누릅니다.
3. 열린 화면 위쪽의 **compare across forks** 를 누르면 고르는 칸이 넷이 됩니다. 네 칸을 아래처럼 맞춥니다.

   | 칸 | 고를 값 | 뜻 |
   |---|---|---|
   | base repository | `embedded-bigshort/smart-safe` | 받는 쪽 — 원 저장소 |
   | base | `main` | 원 저장소의 main 으로 |
   | head repository | `<내아이디>/smart-safe` | 보내는 쪽 — 내 포크 |
   | compare | `feature/solenoid` | 내가 푸시한 브랜치 |

4. 아래쪽 칸에 **제목**과 **본문**을 씁니다. 본문은 양식이 자동으로 들어와 있으니 빈칸만 채웁니다(6장 «PR 작성법»).
5. **Allow edits from maintainers** 가 보이면 켜 둡니다(6-4 «PR 을 열 때 화면에서 고르는 것»).
6. **맨 마지막에** **Create pull request** 를 누릅니다. 옆 화살표 메뉴의 초안(Create draft pull request)은 고르지 않습니다(6-4 절에서 이유를 설명합니다).

PR 이 열리면 7장 «리뷰어 지정»대로 리뷰를 기다립니다.

<!-- 캡처 자리 — PR 화면(노란 배너, compare across forks 네 칸). 포크와 푸시된 브랜치가 실제로 있어야 찍을 수 있어 비워 둠.
     첫 PR 때 찍어 docs/images/46-pr.png 로 저장한 뒤 아래 한 줄의 주석을 풀어 주세요
![노란 배너와 compare across forks 네 칸](images/46-pr.png)
-->

### 4-7. 리뷰 반영

같은 브랜치에서 고친 뒤 **＋ 로 담고, 커밋하고, 왼쪽 아래 동기화 아이콘(🔄)을 누릅니다.** 열려 있는 PR 에 자동으로 붙습니다. **PR 을 새로 열지 않습니다.**

푸시가 거절되면 9-6 «푸시가 rejected 로 거절된다» 를 보세요.

### 4-8. 머지 후 정리

1. 웹에서 PR 이 **Merged** 인지 확인합니다.
2. 4-1 «main 최신화» 대로 main 을 최신화합니다.
3. 명령 팔레트 **Git: Delete Branch** 로 기능 브랜치를 지웁니다(로컬).
4. **…(More Actions) → Delete Remote Branch** 로 내 포크의 브랜치도 지웁니다.

### 4-9. (선택) 터미널과 GitHub Desktop

**이 문서는 VS Code 만 안내합니다.** 아래 도구로도 같은 일을 할 수 있지만, 안내를 늘리지 않으려고 공식 문서 링크만 둡니다.

| 도구 | 쓰려면 | 공식 문서 |
|---|---|---|
| **터미널** (`git`·`gh`) | 추가 설치 없음(gh 는 따로 설치) | [GitHub CLI 매뉴얼](https://cli.github.com/manual/) |
| **GitHub Desktop** | 따로 설치 — https://desktop.github.com | [GitHub Desktop 문서 (한국어)](https://docs.github.com/ko/desktop/overview/getting-started-with-github-desktop) |

- 어느 도구를 쓰든 2-4 설정, 6장 PR 양식, 8장 커밋 규칙, 10장 금지 사항은 똑같이 지킵니다.
- 9장 «자주 하는 실수와 해결»의 복구 명령은 전부 터미널 명령입니다. VS Code 를 쓰더라도 그때는 **Terminal → New Terminal** 로 터미널을 엽니다.
- GitHub Desktop 으로 클론하면 «How are you planning to use this fork?» 가 뜹니다. 반드시 **To contribute to the parent project** 를 고르세요. 안 그러면 PR 이 원 저장소로 가지 않습니다.

## 5. 포크를 원 저장소와 맞추기 · 충돌 해결

### 5-1. 언제 맞추나

- **새 기능 브랜치를 만들기 직전, 매번.**
- PR 이 오래 열려 있는 동안 main 이 많이 바뀌었을 때도 맞춥니다. PR 화면에 «This branch has conflicts» 가 뜨거나 관리자가 «main 과 충돌» 이라고 알려 오면 그때입니다.
- main 으로 바꾸기 전에 지금 브랜치의 변경을 커밋합니다. 커밋하지 않은 변경이 있으면 `git switch main` 이 «would be overwritten by checkout» 으로 막힐 수 있습니다. 막히면 `git stash` 로 잠시 치워 두고, 원래 브랜치로 돌아와서 `git stash pop` 합니다.

### 5-2. 웹 «Sync fork» 버튼 (가장 쉬움)

1. 내 포크 페이지(`https://github.com/<내아이디>/smart-safe`)를 엽니다.
2. 파일 목록 위의 **Sync fork** 드롭다운을 누릅니다.
3. 원 저장소에서 들어올 커밋 내용을 확인하고 **Update branch** 를 누릅니다.
   - 드롭다운에 «Discard … commits» 버튼이 같이 보이면 **누르지 말고** 9-2 «main 에서 바로 작업했다» 로 갑니다. 누르면 내 포크 main 에 있던 커밋이 사라집니다.
4. VS Code 에서 로컬 main 도 받아옵니다 — 왼쪽 아래 브랜치를 `main` 으로 바꾸고 **…(More Actions) → Pull**.

- 이때 충돌이 있으면, 깃허브가 충돌을 풀 PR 을 만들라고 안내합니다. 이건 **내 포크 main 에 내 커밋이 들어가 있다는 뜻**입니다(9-2 «main 에서 바로 작업했다»). main 에서 작업하지 않았다면 Sync fork 에서 충돌은 나지 않습니다.
- 같은 일을 터미널에서 하려면 `gh repo sync <내아이디>/smart-safe` 를 씁니다. 충돌이 있으면 동기화하지 못하고 멈춥니다. 이때 `--force` 는 **쓰지 않습니다**. 내 포크 main 을 원 저장소로 덮어써서 거기 있던 커밋이 사라집니다.

### 5-3. 터미널: `git fetch upstream` + merge

```bash
git switch main
git fetch upstream
git merge --ff-only upstream/main
git push origin main
```

- 5-1 «언제 맞추나» 의 주의대로, 실행 전에 지금 브랜치의 변경을 커밋해 둡니다.
- `--ff-only` 는 «내 main 에 원 저장소에 없는 커밋이 섞여 있으면 멈춰라»는 안전장치입니다. 멈추면 9-2 «main 에서 바로 작업했다» 를 보세요.
- `git push origin main` 은 깃허브의 내 포크 main 도 같이 맞춰 둡니다.

### 5-4. 작업 중인 기능 브랜치에 최신 main 넣기 — merge(권장) 또는 rebase

먼저 5-2 «웹 Sync fork 버튼» 이나 5-3 «터미널» 방법으로 로컬 main 을 최신으로 만듭니다.

**merge (권장 — 강제 푸시가 필요 없음)**

1. 왼쪽 아래 브랜치를 `feature/solenoid` 로 바꿉니다.
2. 명령 팔레트 → **Git: Merge...** → `main` 을 고릅니다.
3. **빌드를 다시 확인**하고(4-3 «빌드 확인») 왼쪽 아래 **동기화 아이콘(🔄)** 을 누릅니다.

충돌이 나면 5-5 «충돌이 났을 때 해결 순서» 로 갑니다. 터미널로 하려면 `git switch feature/solenoid`, `git merge main -m "main 최신 반영 - feature/solenoid 에 합침"`, `git push` 를 차례로 실행합니다.

**rebase (익숙한 사람만)**

```bash
git switch feature/solenoid
git rebase main
pio run
git push --force-with-lease
```

- rebase 는 커밋을 새로 만들기 때문에 강제 푸시가 필요합니다. 강제 푸시를 해도 되는 조건은 10장 «하면 안 되는 것» 1번에 있습니다.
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
4. **빌드 확인**: `pio run` 이 `[SUCCESS]` 여야 합니다. 충돌을 «글자상» 풀어도 코드가 깨질 수 있습니다.
5. **담기**: `git add <파일>` 을 실행합니다(VS Code 는 **+ Stage Changes**).
6. **마무리**
   - merge 중이었으면: `git commit -m "main 최신 반영 - 솔레노이드 브랜치 충돌 정리"`
   - rebase 중이었으면: `git rebase --continue` (편집기가 뜨면 `Esc` 를 누르고 `:wq` 를 친 뒤 Enter)
7. **푸시**: merge 는 `git push`, rebase 는 `git push --force-with-lease` 입니다(조건은 10장 1번).

- **되돌리고 싶으면**: `git merge --abort` 나 `git rebase --abort` 를 칩니다. 시작 전 상태로 돌아갑니다.
- 혼자 풀기 어려우면 거기서 멈추고 PR 댓글이나 팀 채팅으로 도움을 요청하세요. 억지로 푼 충돌이 가장 위험합니다.

---

## 6. PR 작성법

### 6-1. 제목

커밋 첫 줄과 같은 꼴 **«[대상] [작업 요약] - [세부]»** 으로 씁니다(8장 «커밋 메시지 규칙»).

- 예: `솔레노이드 모듈 구현 - 통전 4초 자동 차단·잠김 상태 출력`

### 6-2. 본문 양식

원 저장소에 PR 템플릿(`.github/pull_request_template.md`)이 있어서, PR 을 열면 본문 칸이 아래 양식으로 **자동으로 채워집니다**. 빈칸만 채우면 됩니다. 칸마다 꺾쇠 주석으로 «무엇을 적는지» 안내가 들어 있는데, 이 주석은 PR 화면에 보이지 않으니 그대로 둬도 됩니다. 본문이 비어 있으면(템플릿이 아직 main 에 안 들어갔을 때) 아래를 복사해 붙이세요. `리뷰 요청: @devhwaseop` 줄은 지우지 마세요(7장 «리뷰어 지정»).

~~~markdown
<!--
꺾쇠 주석 안의 글은 PR 화면에 보이지 않습니다. 지우지 않아도 됩니다.
제목은 커밋 첫 줄과 같은 꼴로 적어 주세요: «[대상] [작업 요약] - [세부]» (feat: 같은 영문 접두사 없이)
예: 솔레노이드 모듈로 떼기 - 구동·OT 읽기를 src/solenoid.cpp 로 옮김
-->

리뷰 요청: @devhwaseop
<!-- 위 줄은 그대로 두어 주세요. 관리자에게 알림이 갑니다. -->

## 관련 이슈

<!-- 이 PR 로 끝나는 이슈 번호를 적어 주세요. «Closes #번호» 로 적으면 PR 이 합쳐질 때 그 이슈가 자동으로 닫힙니다.
     이슈를 끝내지 않는 PR 이면 «#번호 관련» 처럼 적어 주세요. -->
Closes #

## 변경 사항

<!-- 바꾼 파일·함수·동작을 한두 줄씩 적어 주세요.
     예: main.cpp 의 솔레노이드 묶음을 src/solenoid.cpp 로 옮김 · include/solenoid.h 추가 -->
-

## 변경 이유

<!-- 어떤 문제를 풀려고, 또는 어떤 요구사항 때문에 바꿨는지 적어 주세요. 이슈에 다 적혀 있으면 «이슈 내용대로» 로 충분합니다. -->
-

## 테스트

<!-- 해 본 것만 체크해 주세요([ ] 를 [x] 로). 못 한 시험은 체크하지 말고 «못 함» 이라고 적어 주세요.
     확인하지 않은 것을 확인했다고 적지 않는 것이 리뷰에 더 도움이 됩니다. -->
- [ ] `pio run` 빌드 성공 (경고가 있으면 아래 출력 상자에 붙여 주세요)
- [ ] `python3 scripts/doc_check.py` 통과 (문서·코드 일치 — PR 을 열면 깃허브 액션도 같은 검사를 돌립니다)
- [ ] 시리얼 가상 테스트 또는 실제 부품으로 동작 확인 (무엇을 했고 무엇이 나왔는지)
- [ ] `.env`·비밀번호·토큰 같은 비밀값을 커밋하지 않음

```text
(빌드·시리얼 출력 가운데 중요한 줄 — RAM·Flash 사용량과 [SUCCESS] 줄 등)
```

## 리뷰 요청 사항 (선택)

<!-- 특히 봐 주었으면 하는 곳, 고민한 점, 먼저 합쳐져야 하는 다른 PR(«#번호 머지 후에 봐 주세요»)을 적어 주세요. 없으면 비워 두세요. -->
-
~~~

- **확인하지 않은 것을 «확인했다»고 쓰지 않습니다.** 실기 시험을 못 했으면 못 했다고 적는 게 리뷰에 더 도움이 됩니다.

### 6-3. 작은 PR 로 나누기 (팀 약속)

- **한 PR = 한 가지 목적**입니다. 모듈 하나, 버그 하나, 문서 하나.
- 기능 구현과 «서식 정리·파일 이동·이름 바꾸기»를 한 PR 에 섞지 않습니다. 섞으면 진짜 바뀐 곳이 묻힙니다.
- 큰 기능은 단계로 나눠 PR 을 여러 개 냅니다. 예를 들어 먼저 핀 정의와 초기화, 다음으로 동작 로직, 마지막으로 MQTT 상태 보고 순서로 나눕니다.
- 바뀐 줄이 수백 줄을 넘기면, 나눌 수 있는지 먼저 봅니다.
- 다른 사람 PR 이 먼저 머지돼야 하는 경우엔 본문에 «#번호 머지 후에 봐 주세요» 라고 적습니다.

### 6-4. PR 을 열 때 화면에서 고르는 것

- **초안(Draft) PR 은 쓰지 않습니다.** 역할표상 «초안을 리뷰 준비 상태로 바꾸기»가 쓰기 권한부터라, 읽기 권한에서는 초안을 리뷰 준비로 못 바꿀 수 있습니다. 다 된 다음 일반 PR 로 엽니다.
- **«Allow edits from maintainers»** 체크박스가 보이면 켜 둡니다. 포크에 워크플로가 있으면 이름이 «Allow edits and access to secrets by maintainers» 로 바뀝니다.
  - 내 포크에는 Secrets 를 등록한 적이 없으니 이 이름이어도 켜도 됩니다.
  - 켜 두면 관리자가 작은 수정을 내 PR 브랜치에 직접 넣어 줄 수 있습니다.
  - 그 경우 내 PC 브랜치가 뒤처질 수 있으니 **푸시 전에 `git pull --no-edit`** 하는 습관을 들입니다.
  - 이 저장소처럼 private 포크에서 이 체크박스가 보이는지는 아직 확인하지 못했습니다. 안 보이면 그냥 넘어가면 됩니다.

### 6-5. 이슈를 열 때 — 양식 고르기

이슈를 새로 열면 **«리팩터링 (코드 옮기기·정리)» · «기능 추가·변경» · «버그 신고»** 중 하나를 고르는 화면이 먼저 나옵니다. 고르면 칸마다 무엇을 적는지 설명과 회색 예시 글이 보이고, 라벨(`refactor` · `enhancement` · `bug`)이 자동으로 붙습니다. 이미 들어 있는 글은 기본값이라 필요 없으면 지우면 됩니다. 빈 이슈는 관리자만 열 수 있습니다. 양식 파일은 `.github/ISSUE_TEMPLATE/` 에 있습니다.

---

## 7. 리뷰어 지정 — 무엇이 자동이고 무엇을 해야 하나

### 7-1. 사실부터

- **팀원(읽기 권한)은 PR 오른쪽의 Reviewers·Assignees 를 직접 바꿀 수 없습니다.** GitHub 역할표상 리뷰 요청과 담당자 지정은 읽기 권한으로 할 수 없습니다. Reviewers 옆 톱니바퀴가 없거나 눌러도 바뀌지 않는 것은 **정상**입니다.
- **GitHub 의 기본 자동 지정 기능(파일 담당자를 적어 두는 CODEOWNERS 와 팀 자동 배정)은 이 저장소에서 쓸 수 없습니다.** GitHub Free 조직의 private 저장소는 이 기능의 제공 대상이 아닙니다.
- 그래서 자동 지정은 원 저장소의 GitHub Actions(저장소 안에서 자동으로 도는 작업) 워크플로 **`.github/workflows/auto-request-review.yml`** 이 맡습니다. PR 이 열리면(또는 다시 열리면) `devhwaseop` 을 **담당자(Assignees)와 리뷰어(Reviewers)** 로 겁니다. 팀원이 할 일은 없습니다.
  - 이 워크플로는 main 에 들어가 있고 포크 PR 에서도 돕니다. 2026-11-13 시험 PR #1 에서 PR 을 연 지 11초 만에 `github-actions[bot]` 이 `devhwaseop` 을 담당자와 리뷰어로 걸었고, 2026-11-29 시험 PR #5 에서도 담당자 지정이 다시 됐습니다.
  - 혹시 PR 오른쪽이 비어 있으면 워크플로가 실패한 것입니다. 그래도 아래 멘션으로 알림은 갑니다.
  - 이 저장소는 리뷰어를 한 명만 걸 수 있습니다(GitHub Free 조직 private 저장소 제약). 리뷰어는 `devhwaseop` 한 명입니다.

### 7-2. 팀원이 매번 할 일 (자동 지정이 되든 안 되든)

1. PR 본문 맨 위 «리뷰 요청: **`@devhwaseop`**» 줄을 남깁니다(6-2 «본문 양식» 에 이미 들어 있습니다). 멘션하면 관리자에게 알림이 갑니다.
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
   - VS Code: 메시지 칸에서 첫 줄을 쓰고 한 줄 띄운 뒤 본문을 씁니다.
   - 터미널: `git commit -m "첫 줄" -m "본문"`
6. 한 커밋에는 한 가지 변경만 담습니다.
7. git 이 자동으로 만드는 첫 줄(`Merge branch …`, `Revert "…"`)은 고치지 않아도 됩니다. 직접 쓰는 `-m` 메시지는 위 규칙을 따릅니다. 그래서 직접 병합할 때는 5-4 «작업 중인 기능 브랜치에 최신 main 넣기» 처럼 `-m` 을 줍니다.

### 8-2. 예시

아래 «좋음» 칸의 세부 수치는 꼴을 보이기 위한 예시입니다.

| 좋음 | 나쁨 | 왜 나쁜가 |
|---|---|---|
| `솔레노이드 모듈 구현 - 통전 4초 자동 차단·잠김 상태 출력` | `feat: add solenoid module` | 영문 접두사·영어 문장 |
| `도어센서 입력 수정 - 채터링 디바운스 추가` | `fix door sensor` | 영어 문장, 무엇을 고쳤는지 없음 |
| `부저 경고음 추가 - 인증 3회 실패 시 반복 울림` | `수정` | 대상·내용이 하나도 안 보임 |
| `ESP32 OTA 업로드 설정 정리 - 업로드 포트·속도 값 통일` | `OTA, 설정, 문서 수정함` | 꼴을 안 지킴, 나열을 쉼표로 함 |

---

## 9. 자주 하는 실수와 해결

### 9-1. 원 저장소를 클론해 버렸다 (푸시하면 403)

- **증상**: `git push` 하면 `Permission to embedded-bigshort/smart-safe.git denied` 와 `403` 이 섞인 오류가 납니다.
- **원인**: `origin` 이 내 포크가 아니라 원 저장소를 가리키고 있습니다. 읽기 권한이라 푸시가 거절됩니다.
- **해결** (작업한 내용은 그대로 살립니다):
  1. 포크가 아직 없으면 2-2 «포크 만들기» 로 먼저 만듭니다.
  2. **Terminal → New Terminal** 로 터미널을 열고 아래를 실행해 원격 이름을 바로잡습니다.

     ```bash
     git remote -v
     git remote rename origin upstream
     git remote add origin https://github.com/<내아이디>/smart-safe.git
     git fetch origin
     git branch --show-current
     ```

  3. 마지막 줄이 지금 브랜치 이름을 보여 줍니다. `main` 이면 9-2 «main 에서 바로 작업했다» 의 (a)나 (b) 로 기능 브랜치를 먼저 만듭니다.
  4. 그 기능 브랜치 이름으로 푸시합니다. 예: `git push -u origin feature/solenoid`
  5. `git remote -v` 가 2-5 «준비가 끝났는지 확인» 에서 본 `origin` 과 `upstream` 두 원격(각각 fetch·push 한 줄씩, 모두 네 줄)과 같아졌는지 확인합니다.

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
- **해결**: 5-4 «작업 중인 기능 브랜치에 최신 main 넣기» 와 5-5 «충돌이 났을 때 해결 순서» 를 따릅니다.
- **예방**:
  - 새 브랜치를 만들기 전에는 **항상** main 을 최신화합니다(5-1 «언제 맞추나»).
  - PR 은 작게, 빨리 냅니다(6-3 «작은 PR 로 나누기»).

### 9-4. 비밀값(.env·비밀번호·토큰)을 커밋했다

먼저 알아 둘 것이 있습니다.
- `.gitignore` 에 `.env` 가 이미 들어 있습니다.
- 실제 값이 든 `.env` 파일들은 커밋되지 않습니다. env 파일 가운데 저장소에 있는 것은 값이 빠진 양식 4개(`worker/`·`rpi/`·`cloud/`·`src/` 의 `.env.example`)뿐입니다.
- **주의**: 펌웨어 비밀값(브로커 비밀번호·서명 키·무선 업로드 비밀번호)은 빌드할 때 `src/.env` 에서 넣습니다(`scripts/load_firmware_secrets.py`). 새 비밀값도 코드에 적지 말고 이 방식을 따르세요.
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
  - 그다음 `git add <그 파일>` 을 하고 `git commit -m "<원래 커밋 메시지>"` 로 다시 커밋합니다.
  - 이때 `git rm --cached` 는 **쓰지 않습니다.** 쓰면 다음 커밋에서 그 소스 파일이 저장소에서 지워집니다.

- **(b) 이미 푸시했으면 (내 포크든 PR 이든)**
  1. **바로 관리자에게 알립니다.** 그 비밀번호·키는 바꿔야 합니다.
  2. 다음 커밋으로 지워도 **깃 이력에는 남습니다.** 직접 이력을 고치거나 강제 푸시를 시도하지 말고 관리자 안내를 따르세요.

### 9-5. 빌드를 안 해 보고 PR 을 열었다

- **증상**: 관리자가 받아서 빌드하면 실패하고, 리뷰가 늦어집니다.
- **해결**: 지금이라도 `pio run` 으로 빌드합니다. 실패하면 고쳐서 같은 브랜치에 푸시하고, 결과를 PR 본문 «테스트» 칸의 출력 상자에 붙입니다. 규칙은 10장 «하면 안 되는 것» 5번입니다.

### 9-6. 푸시가 rejected 로 거절된다

- **증상**: `! [rejected] … (fetch first)` 나 `non-fast-forward` 가 뜹니다.
- **원인**: 원격 브랜치에 내 PC 에 없는 커밋이 있습니다. 관리자가 내 PR 브랜치를 직접 고쳤거나, 다른 PC 에서 푸시한 경우입니다.
- **해결**: `git pull --no-edit` 로 받아 합친 뒤(충돌이 나면 5-5 «충돌이 났을 때 해결 순서») `git push` 합니다(10장 «하면 안 되는 것» 1번).
  - «Need to specify how to reconcile divergent branches» 로 멈추면 2-4 의 `pull.rebase false` 줄을 먼저 실행합니다.

### 9-7. 푸시가 GH007 로 거절된다 (이메일 비공개)

- **증상**: 푸시하면 `GH007: Your push would publish a private email address` 가 뜹니다.
- **원인**: 깃허브 계정에 «Keep my email addresses private» 와 «Block command line pushes that expose my email» 이 켜져 있는데, 커밋을 실제 메일 주소로 만들었습니다.
- **해결**:
  1. 2-4 «커밋 이름·이메일과 pull 방식» 에서 정한 이메일을 `…@users.noreply.github.com` 주소로 바꿉니다.

     ```bash
     git config --local user.email "<내 noreply 주소>"
     git commit --amend --reset-author --no-edit
     ```

  2. 다시 푸시합니다. 처음 올리는 브랜치였으면 `git push -u origin <브랜치 이름>` 으로 올립니다.
  3. `git commit --amend --reset-author --no-edit` 는 **마지막 커밋 1개만** 새 이메일로 고칩니다. 실제 주소로 만든 커밋이 여러 개면 관리자에게 물어보세요.

---

## 10. 하면 안 되는 것

1. **강제 푸시(`--force`)로 남의 커밋을 덮기**
   - 원 저장소에는 권한상 불가능합니다.
   - 하지만 관리자가 내 PR 브랜치에 넣은 커밋이나 함께 쓰는 브랜치는 내 `--force` 한 번으로 사라질 수 있습니다.
   - 푸시가 거절되면 `git pull --no-edit` 이 먼저입니다(9-6 «푸시가 rejected 로 거절된다»).
   - 예외는 **내 포크의, 내 커밋만 있는 내 브랜치**에 `--force-with-lease` 를 쓰는 경우뿐입니다(5-4 의 rebase, 9-2 의 (c)).
   - 관리자가 그 브랜치에 커밋을 넣었을 수 있으면(6-4 에서 설명한 «Allow edits from maintainers») rebase·강제 푸시 대신 merge 를 씁니다.
2. **`.env`·비밀번호·토큰·키를 커밋하기**
   - 한 번 푸시하면 이력에 남아 지우기 어렵고, 키를 바꿔야 합니다(9-4 «비밀값을 커밋했다»).
3. **남의 PR 을 승인 없이 머지해 달라고 요청하기**: 머지 판단은 관리자가 합니다. 리뷰가 끝나기 전에 머지를 재촉하지 않습니다.
4. **main 에 직접 커밋하기 · 남의 포크나 브랜치에 허락 없이 푸시하기**
5. **빌드가 실패한 상태로 PR 열기 · 남의 코드 대량 서식 변경을 내 PR 에 섞기**
   - PR 전과 리뷰 반영 커밋 뒤마다 `pio run` 이 `[SUCCESS]` 여야 하고, 그 결과를 본문 «테스트» 칸의 출력 상자에 붙입니다.
   - PR 을 열면 «문서·코드 일치 검사» 워크플로가 자동으로 돕니다. 포크에서 연 PR 에서도 승인 없이 돌아 통과하는 것을 확인했습니다(2026-11-29 시험 PR #5). 다만 빌드는 자동으로 하지 않아서 `pio run` 은 각자 확인합니다.

---

## 11. 참고한 공식 문서

**GitHub** (2026-11-12 조회)

- [포크의 권한·가시성](https://docs.github.com/en/pull-requests/reference/forks) — private 포크, 권한 회수 시 삭제, 소유자 열람
- [저장소 포크하기 (한국어)](https://docs.github.com/ko/pull-requests/collaborating-with-pull-requests/working-with-forks/fork-a-repo)
- [포크 동기화](https://docs.github.com/en/pull-requests/how-tos/work-with-forks/syncing-a-fork) · [포크에서 PR 만들기](https://docs.github.com/en/pull-requests/how-tos/create-pull-requests/creating-a-pull-request-from-a-fork)
- [관리자의 PR 브랜치 편집 허용](https://docs.github.com/en/pull-requests/how-tos/work-with-forks/allowing-changes-to-a-pull-request-branch-created-from-a-fork) · [리뷰 요청하기](https://docs.github.com/en/pull-requests/how-tos/create-pull-requests/requesting-a-pull-request-review)
- [조직 저장소 역할](https://docs.github.com/en/organizations/managing-user-access-to-your-organizations-repositories/managing-repository-roles/repository-roles-for-an-organization) · [요금제별 기능](https://docs.github.com/en/get-started/learning-about-github/githubs-plans) · [CODEOWNERS 제공 범위](https://docs.github.com/en/repositories/managing-your-repositorys-settings-and-features/customizing-your-repository/about-code-owners)
- [커밋 이메일 설정](https://docs.github.com/en/account-and-profile/how-tos/email-preferences/setting-your-commit-email-address) · [알림 설정](https://docs.github.com/en/subscriptions-and-notifications/get-started/configuring-notifications)

**VS Code** — 이 문서의 주 경로

- [소스 제어 개요](https://code.visualstudio.com/docs/sourcecontrol/overview) · [저장소·원격](https://code.visualstudio.com/docs/sourcecontrol/repos-remotes)
- [브랜치](https://code.visualstudio.com/docs/sourcecontrol/branches-worktrees) · [충돌 해결](https://code.visualstudio.com/docs/sourcecontrol/merge-conflicts)

**다른 도구** (선택 — 4-9)

- [GitHub CLI 매뉴얼](https://cli.github.com/manual/) · [GitHub Desktop 문서 (한국어)](https://docs.github.com/ko/desktop/overview/getting-started-with-github-desktop)

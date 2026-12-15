import Foundation

extension AppLanguage {
    // Newline-delimited UTF-8 localization tables (one key list and one value block per language).
    static let strings: [String: [String: String]] = {
        let keys = rawKeys.split(separator: "\n", omittingEmptySubsequences: false).map(String.init)
        var result: [String: [String: String]] = [:]
        result.reserveCapacity(rawTables.count)
        for (code, block) in rawTables {
            let values = block.split(separator: "\n", omittingEmptySubsequences: false)
            var table: [String: String] = [:]
            table.reserveCapacity(keys.count + (code == "en" ? englishOnlyStrings.count : 0))
            for (key, value) in zip(keys, values) {
                table[key] = String(value)
            }
            if code == "en" {
                for (key, value) in englishOnlyStrings {
                    table[key] = value
                }
            }
            result[code] = table
        }
        return result
    }()

    // English-only technical/backend errors (AppLanguage.t falls back to "en" automatically).
    private static let englishOnlyStrings: [String: String] = [
        "menu.checkUpdates": "Check for Updates…",
        "direct.noInterface": "No active IPv4 interface",
        "direct.passwordHelp": "Password & access token",
        "direct.passwordTitle": "Host Password",
        "direct.passwordPlaceholder": "New password (6+ chars)",
        "direct.passwordSave": "Save",
        "direct.passwordRemove": "Remove",
        "direct.passwordHint": "Login accepts this password or the access token (Argon2id).",
        "direct.passwordSetHint": "Password active (Argon2id). Enter a new one to change, or remove it.",
        "direct.passwordTooShort": "Password must be 6–256 characters.",
        "direct.tokenTitle": "Access Token",
        "direct.copyToken": "Copy Token",
        "direct.tokenCopied": "Copied",
        "devices.errorTitle": "Could not load devices",
        "alert.openFailed": "Could not open {name}",
        "alert.checkNetwork": "Check that both devices are reachable on your LAN or VPN.",
        "ai.directFailed": "HyperDesk couldn’t start on this port.",
    ]

    private static let rawKeys = """
    menu.local
    menu.connected
    menu.looking
    menu.noPeers
    menu.controlling
    menu.unavailable
    menu.open
    menu.quit
    status.connected
    status.ready
    status.setupNeeded
    status.offline
    perm.title
    perm.screenName
    perm.screenDesc
    perm.accessibilityName
    perm.accessibilityDesc
    perm.grant
    perm.granted
    share.title
    share.scanOrCopy
    share.copied
    share.copyLink
    direct.title
    direct.active
    direct.inactive
    direct.rotateHelp
    direct.portTooltip
    direct.portTitle
    direct.portApply
    direct.portHint
    direct.portInvalid
    devices.title
    devices.looking
    devices.emptyTitle
    devices.emptySub
    devices.controlling
    devices.online
    devices.offline
    devices.connect
    devices.connected
    devices.show
    footer.remoteUnlock
    footer.remoteUnlockHelp
    footer.launchAtLogin
    update.ok
    ai.copy
    ai.copied
    devices.wake
    devices.wakeSentVia
    devices.wakeFailed
    time.justNow
    time.minAgo
    time.hourAgo
    time.dayAgo
    """

    private static let rawTables: [(String, String)] = [
        ("en", """
        HyperDesk · LAN / VPN
        HyperDesk · {count} connected
        Looking for desktops…
        No other HyperDesk desktops online
        {name} · Controlling this Mac
        {name} · Unavailable
        Open HyperDesk…
        Quit HyperDesk
        {count} connected
        Ready
        Setup needed
        Offline
        macOS permissions needed
        Screen Recording
        View this Mac’s screen
        Accessibility
        Control mouse and keyboard
        Grant
        Granted
        Share This Mac
        Scan with your phone, or copy the link
        Copied
        Copy Link
        LAN / VPN Network
        All interfaces active · choose an address to share
        Sharing paused · turn on to accept LAN / VPN connections
        Reset access token and sign out existing browsers
        Click to change port
        HyperDesk Port
        Apply
        1024-65535 (excluding 7442)
        Enter a port between 1024 and 65535 (not 7442).
        My Devices
        Looking for devices on your LAN…
        No other devices yet
        Open HyperDesk on another computer on your LAN, or add a peer over your VPN.
        Controlling this Mac
        Online
        Offline
        Connect
        Connected
        Show
        Remote unlock
        Allow typing your password remotely on the macOS Lock Screen
        Launch at login
        OK
        Copy for AI
        Copied · Paste to AI
        Wake
        Wake packet sent via {host}
        Wake failed
        just now
        {n}m ago
        {n}h ago
        {n}d ago
        """),
        ("zh-Hans", """
        HyperDesk · 局域网 / VPN
        HyperDesk · {count} 个已连接
        正在查找设备…
        暂无其他在线 HyperDesk 设备
        {name} · 正在控制此 Mac
        {name} · 不可用
        打开 HyperDesk…
        退出 HyperDesk
        {count} 个已连接
        就绪
        待授权
        离线
        需要 macOS 权限
        屏幕录制
        查看此 Mac 的屏幕画面
        辅助功能
        远程控制鼠标与键盘
        去授权
        已授权
        共享此 Mac
        用手机扫码，或复制链接
        已复制
        复制链接
        局域网 / VPN
        所有网卡已启用 · 选择要分享的地址
        共享已暂停 · 开启以接受局域网或 VPN 连接
        重置访问令牌并注销已登录的浏览器
        点击修改端口
        HyperDesk 端口
        应用
        1024-65535（不含 7442）
        请输入 1024 至 65535 之间的端口（不能为 7442）。
        我的设备
        正在查找局域网设备…
        暂无其他设备
        在局域网的另一台电脑上打开 HyperDesk，或通过 VPN 添加已保存设备。
        正在控制此 Mac
        在线
        离线
        连接
        已连接
        切换
        远程解锁
        允许在 macOS 锁屏界面远程输入密码
        开机自启
        好
        复制给 AI 排错
        已复制 · 粘贴给 AI
        唤醒
        已通过 {host} 发送唤醒包
        唤醒失败
        刚刚
        {n} 分钟前
        {n} 小时前
        {n} 天前
        """),
        ("zh-Hant", """
        HyperDesk · 區域網路 / VPN
        HyperDesk · {count} 個已連線
        正在搜尋裝置…
        目前無其他線上 HyperDesk 裝置
        {name} · 正在控制此 Mac
        {name} · 無法使用
        開啟 HyperDesk…
        結束 HyperDesk
        {count} 個已連線
        就緒
        待授權
        離線
        需要 macOS 權限
        螢幕錄製
        檢視此 Mac 的螢幕畫面
        輔助使用
        遠端控制滑鼠與鍵盤
        前往授權
        已授權
        分享此 Mac
        用手機掃碼，或複製連結
        已複製
        複製連結
        區域網路 / VPN
        所有介面已啟用 · 選擇要分享的位址
        分享已暫停 · 開啟以接受區域網路或 VPN 連線
        重設存取權杖並登出現有瀏覽器
        點擊變更連接埠
        HyperDesk 連接埠
        套用
        1024-65535（不含 7442）
        請輸入 1024 至 65535 之間的連接埠（不可為 7442）。
        我的裝置
        正在搜尋區域網路裝置…
        尚無其他裝置
        在區域網路的另一台電腦開啟 HyperDesk，或透過 VPN 新增已儲存裝置。
        正在控制此 Mac
        線上
        離線
        連線
        已連線
        切換
        遠端解鎖
        允許在 macOS 鎖定畫面遠端輸入密碼
        登入時啟動
        好
        複製給 AI 排錯
        已複製 · 貼給 AI
        喚醒
        已透過 {host} 傳送喚醒封包
        喚醒失敗
        剛剛
        {n} 分鐘前
        {n} 小時前
        {n} 天前
        """),
        ("ja", """
        HyperDesk · LAN / VPN
        HyperDesk · {count} 件接続中
        デバイスを検索中…
        他にオンラインの HyperDesk デバイスはありません
        {name} · この Mac を操作中
        {name} · 利用不可
        HyperDesk を開く…
        HyperDesk を終了
        {count} 件接続中
        準備完了
        設定が必要
        オフライン
        macOS の権限が必要です
        画面収録
        この Mac の画面を表示
        アクセシビリティ
        マウスとキーボードを操作
        許可
        許可済み
        この Mac を共有
        スマホでスキャンするか、リンクをコピー
        コピー済み
        リンクをコピー
        LAN / VPN ネットワーク
        全インターフェース有効 · 共有するアドレスを選択
        共有停止中 · オンにして LAN / VPN 接続を受け入れ
        アクセストークンをリセットし既存ブラウザを切断
        クリックしてポートを変更
        HyperDesk ポート
        適用
        1024-65535（7442 を除く）
        1024〜65535 のポートを入力してください（7442 は不可）。
        マイデバイス
        LAN 上のデバイスを検索中…
        他のデバイスがまだありません
        同じ LAN 上の別のコンピュータで HyperDesk を開くか、VPN 経由のピアを追加してください。
        この Mac を操作中
        オンライン
        オフライン
        接続
        接続済み
        表示
        リモートロック解除
        macOS のロック画面でリモートからパスワード入力を許可
        ログイン時に起動
        OK
        AI にコピーして診断
        コピー済み · AI に貼り付け
        スリープ解除
        {host} 経由でウェイクパケットを送信しました
        ウェイク失敗
        たった今
        {n}分前
        {n}時間前
        {n}日前
        """),
        ("ko", """
        HyperDesk · LAN / VPN
        HyperDesk · {count}개 연결됨
        데스크톱 검색 중…
        온라인 상태인 다른 HyperDesk 기기가 없습니다
        {name} · 이 Mac 제어 중
        {name} · 사용 불가
        HyperDesk 열기…
        HyperDesk 종료
        {count}개 연결됨
        준비됨
        설정 필요
        오프라인
        macOS 권한 필요
        화면 기록
        이 Mac 화면 보기
        손쉬운 사용
        마우스 및 키보드 제어
        허용
        허용됨
        이 Mac 공유
        휴대폰으로 스캔하거나 링크 복사
        복사됨
        링크 복사
        LAN / VPN 네트워크
        모든 인터페이스 활성 · 공유할 주소 선택
        공유 일시 중지됨 · 켜서 LAN / VPN 연결 허용
        액세스 토큰 재설정 및 기존 브라우저 로그아웃
        클릭하여 포트 변경
        HyperDesk 포트
        적용
        1024-65535 (7442 제외)
        1024~65535 사이의 포트를 입력하세요 (7442 제외).
        내 기기
        LAN에서 기기 검색 중…
        다른 기기가 아직 없습니다
        LAN의 다른 컴퓨터에서 HyperDesk를 열거나 VPN 피어를 추가하세요.
        이 Mac 제어 중
        온라인
        오프라인
        연결
        연결됨
        전환
        원격 잠금 해제
        macOS 잠금 화면에서 원격으로 암호 입력 허용
        로그인 시 실행
        확인
        AI에 복사하여 해결
        복사됨 · AI에 붙여넣기
        깨우기
        {host}을(를) 통해 깨우기 패킷을 보냈습니다
        깨우기 실패
        방금 전
        {n}분 전
        {n}시간 전
        {n}일 전
        """),
        ("de", """
        HyperDesk · LAN / VPN
        HyperDesk · {count} verbunden
        Suche Desktops…
        Keine weiteren HyperDesk-Geräte online
        {name} · Steuert diesen Mac
        {name} · Nicht verfügbar
        HyperDesk öffnen…
        HyperDesk beenden
        {count} verbunden
        Bereit
        Einrichtung
        Offline
        macOS-Berechtigungen erforderlich
        Bildschirmaufnahme
        Bildschirm anzeigen
        Bedienungshilfen
        Maus & Tastatur steuern
        Erlauben
        Erlaubt
        Diesen Mac teilen
        Mit dem Handy scannen oder Link kopieren
        Kopiert
        Link kopieren
        LAN / VPN-Netzwerk
        Alle Schnittstellen aktiv · Adresse zum Teilen wählen
        Freigabe pausiert · Aktivieren für LAN- / VPN-Verbindungen
        Zugriffstoken zurücksetzen und aktive Browser abmelden
        Klicken zum Ändern des Ports
        HyperDesk-Port
        Anwenden
        1024-65535 (ohne 7442)
        Gib einen Port zwischen 1024 und 65535 ein (nicht 7442).
        Meine Geräte
        Suche nach Geräten im LAN…
        Noch keine anderen Geräte
        Öffnen Sie HyperDesk auf einem anderen Computer im LAN oder fügen Sie einen VPN-Peer hinzu.
        Steuert diesen Mac
        Online
        Offline
        Verbinden
        Verbunden
        Anzeigen
        Fernentsperrung
        Passworteingabe auf dem macOS-Sperrbildschirm erlauben
        Beim Start öffnen
        OK
        Für KI kopieren
        Kopiert · In KI einfügen
        Aufwecken
        Wake-Paket über {host} gesendet
        Aufwecken fehlgeschlagen
        gerade eben
        vor {n} Min.
        vor {n} Std.
        vor {n} T.
        """),
        ("fr", """
        HyperDesk · LAN / VPN
        HyperDesk · {count} connecté(s)
        Recherche d’appareils…
        Aucun autre appareil HyperDesk en ligne
        {name} · Contrôle ce Mac
        {name} · Indisponible
        Ouvrir HyperDesk…
        Quitter HyperDesk
        {count} connecté(s)
        Prêt
        Configuration
        Hors ligne
        Autorisations macOS requises
        Enregistrement d’écran
        Afficher l’écran de ce Mac
        Accessibilité
        Contrôler souris et clavier
        Autoriser
        Autorisé
        Partager ce Mac
        Scannez avec votre téléphone ou copiez le lien
        Copié
        Copier le lien
        Réseau LAN / VPN
        Toutes les interfaces actives · choisissez une adresse
        Partage en pause · activez pour accepter les connexions LAN / VPN
        Réinitialiser le jeton et déconnecter les navigateurs
        Cliquer pour modifier le port
        Port HyperDesk
        Appliquer
        1024-65535 (hors 7442)
        Saisissez un port entre 1024 et 65535 (hors 7442).
        Mes appareils
        Recherche d’appareils sur le réseau local…
        Aucun autre appareil
        Ouvrez HyperDesk sur un autre ordinateur du réseau local ou ajoutez un pair VPN.
        Contrôle ce Mac
        En ligne
        Hors ligne
        Connecter
        Connecté
        Afficher
        Déverrouillage distant
        Autoriser la saisie du mot de passe sur l’écran verrouillé
        Ouvrir au démarrage
        OK
        Copier pour l’IA
        Copié · Coller dans l’IA
        Réveiller
        Paquet d’éveil envoyé via {host}
        Échec du réveil
        à l’instant
        il y a {n} min
        il y a {n} h
        il y a {n} j
        """),
        ("es", """
        HyperDesk · LAN / VPN
        HyperDesk · {count} conectado(s)
        Buscando equipos…
        No hay otros equipos HyperDesk en línea
        {name} · Controlando este Mac
        {name} · No disponible
        Abrir HyperDesk…
        Salir de HyperDesk
        {count} conectado(s)
        Listo
        Configuración
        Sin conexión
        Se requieren permisos de macOS
        Grabación de pantalla
        Ver la pantalla de este Mac
        Accesibilidad
        Controlar ratón y teclado
        Permitir
        Permitido
        Compartir este Mac
        Escanea con tu teléfono o copia el enlace
        Copiado
        Copiar enlace
        Red LAN / VPN
        Todas las interfaces activas · elige una dirección
        Compartir en pausa · activa para aceptar conexiones LAN / VPN
        Restablecer token y cerrar sesiones activas
        Haz clic para cambiar el puerto
        Puerto HyperDesk
        Aplicar
        1024-65535 (excepto 7442)
        Introduce un puerto entre 1024 y 65535 (no 7442).
        Mis dispositivos
        Buscando equipos en tu red local…
        Aún no hay otros dispositivos
        Abre HyperDesk en otro equipo de tu LAN o añade un equipo guardado por VPN.
        Controlando este Mac
        En línea
        Sin conexión
        Conectar
        Conectado
        Mostrar
        Desbloqueo remoto
        Permitir escribir la contraseña en la pantalla bloqueada de macOS
        Iniciar al encender
        Aceptar
        Copiar para IA
        Copiado · Pegar en IA
        Despertar
        Paquete de activación enviado mediante {host}
        Error al despertar
        ahora mismo
        hace {n} min
        hace {n} h
        hace {n} d
        """),
        ("pt", """
        HyperDesk · LAN / VPN
        HyperDesk · {count} conectado(s)
        Procurando computadores…
        Nenhum outro computador HyperDesk online
        {name} · Controlando este Mac
        {name} · Indisponível
        Abrir HyperDesk…
        Sair do HyperDesk
        {count} conectado(s)
        Pronto
        Configurar
        Offline
        Permissões do macOS necessárias
        Gravação de Tela
        Ver a tela deste Mac
        Acessibilidade
        Controlar mouse e teclado
        Permitir
        Permitido
        Compartilhar este Mac
        Escaneie com seu celular ou copie o link
        Copiado
        Copiar link
        Rede LAN / VPN
        Todas as interfaces ativas · escolha um endereço
        Compartilhamento pausado · ative para aceitar conexões LAN / VPN
        Redefinir token de acesso e desconectar navegadores
        Clique para alterar a porta
        Porta HyperDesk
        Aplicar
        1024-65535 (exceto 7442)
        Digite uma porta entre 1024 e 65535 (não 7442).
        Meus dispositivos
        Procurando dispositivos na sua rede local…
        Nenhum outro dispositivo ainda
        Abra o HyperDesk em outro computador na sua LAN ou adicione um peer via VPN.
        Controlando este Mac
        Online
        Offline
        Conectar
        Conectado
        Mostrar
        Desbloqueio remoto
        Permitir digitar sua senha na tela bloqueada do macOS
        Iniciar com o sistema
        OK
        Copiar para IA
        Copiado · Colar na IA
        Acordar
        Pacote de ativação enviado via {host}
        Falha ao acordar
        agora
        há {n} min
        há {n} h
        há {n} d
        """),
    ]
}

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.plasma.components as PC3
import org.kde.plasma.extras as PlasmaExtras
import org.kde.plasma.plasma5support as P5
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    required property var backend

    Layout.minimumWidth: Kirigami.Units.gridUnit * 22
    Layout.minimumHeight: Kirigami.Units.gridUnit * 20
    Layout.preferredWidth: Kirigami.Units.gridUnit * 24
    Layout.preferredHeight: Kirigami.Units.gridUnit * 34
    spacing: 0

    // =================================================================
    // HEADER
    // =================================================================
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: headerContent.implicitHeight + Kirigami.Units.largeSpacing * 2
        color: Qt.rgba(Kirigami.Theme.highlightColor.r,
                       Kirigami.Theme.highlightColor.g,
                       Kirigami.Theme.highlightColor.b, 0.06)

        RowLayout {
            id: headerContent
            anchors.fill: parent
            anchors.margins: Kirigami.Units.largeSpacing
            spacing: Kirigami.Units.mediumSpacing

            // iCloud icon in rounded square
            Item {
                Layout.preferredWidth: 36
                Layout.preferredHeight: 36

                Rectangle {
                    anchors.fill: parent
                    radius: 10
                    color: Qt.rgba(Kirigami.Theme.highlightColor.r,
                                   Kirigami.Theme.highlightColor.g,
                                   Kirigami.Theme.highlightColor.b, 0.12)

                    Kirigami.Icon {
                        anchors.centerIn: parent
                        width: 20; height: 20
                        source: "folder-cloud"
                        color: Kirigami.Theme.highlightColor
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1

                PC3.Label {
                    text: "iCloud Drive"
                    font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 2
                    font.weight: Font.Bold
                    font.letterSpacing: -0.3
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }

                PC3.Label {
                    text: {
                        if (!backend.available) return backend.tr("daemon_not_running");
                        if (backend.accountEmail.length > 0) return backend.accountEmail;
                        return backend.status;
                    }
                    font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                    font.weight: Font.Medium
                    opacity: 0.5
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }

            // UX #1 — Status is already shown in the activity row (icon + label)
            // and the compact tray icon, so the header pill is demoted to a
            // small dot that still gives a peripheral-vision cue.
            Rectangle {
                id: headerStatusDot
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: 10
                implicitHeight: 10
                radius: 5
                color: {
                    let s = backend.status;
                    if (s === "idle") return Kirigami.Theme.positiveTextColor;
                    if (s === "syncing" || s === "refreshing") return Kirigami.Theme.highlightColor;
                    if (s === "error") return Kirigami.Theme.negativeTextColor;
                    if (s === "auth_required") return Kirigami.Theme.neutralTextColor;
                    return Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.35);
                }
                Behavior on color { ColorAnimation { duration: 300 } }

                Accessible.role: Accessible.Indicator
                Accessible.name: {
                    let s = backend.status;
                    if (backend.ru) {
                        if (s === "idle") return "Синхронизировано";
                        if (s === "syncing") return "Идёт загрузка";
                        if (s === "refreshing") return "Проверка";
                        if (s === "error") return "Ошибка";
                        if (s === "auth_required") return "Требуется вход";
                        return s;
                    }
                    if (s === "idle") return "Up to date";
                    if (s === "syncing") return "Syncing";
                    if (s === "refreshing") return "Refreshing";
                    if (s === "error") return "Error";
                    if (s === "auth_required") return "Sign-in required";
                    return s;
                }
            }
        }
    }

    // =================================================================
    // PLACEHOLDER — daemon not running
    // =================================================================
    PlasmaExtras.PlaceholderMessage {
        id: daemonDownPlaceholder
        visible: !backend.available && !setupVisible
        Layout.fillWidth: true
        Layout.fillHeight: true
        iconName: "folder-cloud"
        text: backend.tr("daemon_not_running")
        explanation: backend.ru
            ? "Фоновая служба iCloud не запущена."
            : "The iCloud background service isn't running."

        // UX #6 — give the user a one-click way out instead of a shell command.
        PC3.Button {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: Kirigami.Units.smallSpacing
            icon.name: "system-run"
            text: backend.tr("start_daemon")
            highlighted: true
            onClicked: backend.startDaemon()
        }
    }

    // =================================================================
    // LOGIN FLOW — multi-step auth with 2FA support
    // =================================================================
    // SIMPLE RULE: show setup only when
    //   (a) user explicitly asked for setup (forceSetup), OR
    //   (b) daemon is reachable AND has no saved config yet, OR
    //   (c) we're mid-flow inside the auth wizard (twofa/authenticating/success)
    // Once Configured=true (config saved), we NEVER bounce back to login on our own.
    property bool setupVisible: forceSetup
        || (backend.available && !backend.configured)
        || root.authScreen === "authenticating"
        || root.authScreen === "twofa"
        || root.authScreen === "success"
    property bool forceSetup: false
    property string authScreen: "login"  // login, authenticating, twofa, success, error

    // Watch for auth status changes via polling (authStatus D-Bus property)
    property string _prevAuthStatus: ""
    onVisibleChanged: _prevAuthStatus = backend.authStatus

    Timer {
        interval: 500
        running: root.setupVisible && (root.authScreen === "authenticating")
        repeat: true
        onTriggered: {
            let s = backend.authStatus
            if (s === root._prevAuthStatus) return
            root._prevAuthStatus = s

            if (s === "authenticated") {
                root.authScreen = "success"
            } else if (s === "2fa_required") {
                root.authScreen = "twofa"
            } else if (s === "error") {
                root.authError = backend.authError
                root.authScreen = "login"
            }
        }
    }

    // Also check on regular lastAuthResult from _authDs
    Connections {
        target: backend
        function onLastAuthResultChanged() {
            let r = backend.lastAuthResult
            if (!r) return
            if (r === "authenticated") {
                root.authScreen = "success"
            } else if (r === "2fa_required") {
                root.authScreen = "twofa"
            } else if (r.startsWith("error:")) {
                root.authError = r.substring(6)
                root.authScreen = "login"
            }
        }
    }
    property string authError: ""

    // ── LOGIN SCREEN ──
    ColumnLayout {
        visible: root.setupVisible && root.authScreen === "login"
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.mediumSpacing

        Item { Layout.fillHeight: true; Layout.maximumHeight: Kirigami.Units.gridUnit * 2 }

        // Glow + icon
        Item {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 64; Layout.preferredHeight: 64

            Rectangle {
                anchors.centerIn: parent
                width: 72; height: 72; radius: 36
                color: Kirigami.Theme.highlightColor; opacity: 0.12
                // Pulse removed per UX finding #18 — the login screen should
                // feel calm, not beckoning.
            }
            Kirigami.Icon {
                anchors.centerIn: parent
                width: 48; height: 48
                source: "folder-cloud"
                color: Kirigami.Theme.highlightColor
            }
        }

        PC3.Label {
            Layout.alignment: Qt.AlignHCenter
            text: "iCloud Drive"
            font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 4
            font.weight: Font.Bold
        }

        PC3.Label {
            Layout.alignment: Qt.AlignHCenter
            text: backend.tr("sign_in_subtitle")
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            opacity: 0.55
        }

        Item { Layout.preferredHeight: Kirigami.Units.smallSpacing }

        // Email field
        QQC2.TextField {
            id: emailField
            Layout.fillWidth: true
            placeholderText: "Apple ID (email)"
            inputMethodHints: Qt.ImhEmailCharactersOnly
            Keys.onReturnPressed: passField.forceActiveFocus()
            Component.onCompleted: if (root.setupVisible) forceActiveFocus()
        }

        // Password field
        QQC2.TextField {
            id: passField
            Layout.fillWidth: true
            placeholderText: "Password"
            echoMode: TextInput.Password
            Keys.onReturnPressed: {
                if (emailField.text.length > 0 && passField.text.length > 0) {
                    root.authError = ""
                    root.authScreen = "authenticating"
                    backend.authStart(emailField.text, passField.text)
                }
            }
        }

        // Error text
        PC3.Label {
            visible: root.authError.length > 0
            Layout.fillWidth: true
            text: root.authError
            color: Kirigami.Theme.negativeTextColor
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
        }

        Item { Layout.preferredHeight: Kirigami.Units.smallSpacing }

        // Sign In button
        PC3.Button {
            Layout.fillWidth: true
            text: backend.tr("sign_in")
            icon.name: "go-next"
            enabled: emailField.text.length > 0 && passField.text.length > 0
            onClicked: {
                console.log("[iCloud] Sign In clicked, email=" + emailField.text)
                root.authError = ""
                root.authScreen = "authenticating"
                backend.authStart(emailField.text, passField.text)
            }
        }

        Item { Layout.fillHeight: true }

        PC3.Label {
            visible: backend.configured
            Layout.alignment: Qt.AlignHCenter
            text: "Cancel"
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            color: Kirigami.Theme.highlightColor
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: root.forceSetup = false
            }
        }
    }

    // ── AUTHENTICATING SCREEN ──
    Item {
        visible: root.setupVisible && root.authScreen === "authenticating"
        Layout.fillWidth: true
        Layout.fillHeight: true

        ColumnLayout {
            anchors.centerIn: parent
            spacing: Kirigami.Units.largeSpacing

            PC3.BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                running: visible
            }

            PC3.Label {
                Layout.alignment: Qt.AlignHCenter
                text: backend.tr("signing_in")
                font.weight: Font.Medium
                opacity: 0.6
            }
        }
    }

    // ── TWO-FACTOR AUTH SCREEN ──
    ColumnLayout {
        visible: root.setupVisible && root.authScreen === "twofa"
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.mediumSpacing

        Item { Layout.fillHeight: true; Layout.maximumHeight: Kirigami.Units.gridUnit * 2 }

        Kirigami.Icon {
            Layout.alignment: Qt.AlignHCenter
            width: 40; height: 40
            source: "security-high"
            color: Kirigami.Theme.highlightColor
        }

        PC3.Label {
            Layout.alignment: Qt.AlignHCenter
            text: backend.tr("two_factor_title")
            font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 2
            font.weight: Font.Bold
        }

        PC3.Label {
            Layout.alignment: Qt.AlignHCenter
            text: backend.tr("two_factor_hint")
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            opacity: 0.55
            horizontalAlignment: Text.AlignHCenter
        }

        Item { Layout.preferredHeight: Kirigami.Units.mediumSpacing }

        // 2FA code input — simple, reliable
        QQC2.TextField {
            id: codeField
            Layout.fillWidth: true
            Layout.preferredWidth: Kirigami.Units.gridUnit * 12
            Layout.alignment: Qt.AlignHCenter
            placeholderText: "000000"
            maximumLength: 6
            inputMethodHints: Qt.ImhDigitsOnly
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 8
            font.weight: Font.Bold
            font.letterSpacing: 8
            Component.onCompleted: forceActiveFocus()

            // UX #12 — strip any non-digit characters (handles "123 456",
            // "123-456", etc. that paste from macOS/iOS notifications).
            // When 6 digits are present we auto-submit so the user doesn't
            // have to aim for the Verify button.
            property bool _guard: false
            onTextChanged: {
                if (_guard) return
                let cleaned = text.replace(/\D+/g, "").substring(0, 6)
                if (cleaned !== text) {
                    _guard = true
                    text = cleaned
                    _guard = false
                }
                if (cleaned.length === 6) {
                    root.authScreen = "authenticating"
                    backend.submit2FA(cleaned)
                }
            }
            Keys.onReturnPressed: {
                let code = codeField.text.trim()
                if (code.length === 6) {
                    root.authScreen = "authenticating"
                    backend.submit2FA(code)
                }
            }
        }

        Item { Layout.preferredHeight: Kirigami.Units.smallSpacing }

        // Submit button
        PC3.Button {
            Layout.fillWidth: true
            text: backend.tr("verify_code") + " (" + codeField.text.length + "/6)"
            icon.name: "dialog-ok"
            enabled: codeField.text.length === 6
            onClicked: {
                let code = codeField.text.trim()
                root.authError = "Sending code: " + code + "..."
                root.authScreen = "authenticating"
                backend.submit2FA(code)
            }
        }

        // Error from 2FA
        PC3.Label {
            visible: root.authError.length > 0
            Layout.fillWidth: true
            text: root.authError
            color: Kirigami.Theme.negativeTextColor
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
        }

        Item { Layout.preferredHeight: Kirigami.Units.smallSpacing }

        // Back to login
        PC3.Button {
            Layout.alignment: Qt.AlignHCenter
            text: backend.tr("back_to_sign_in")
            flat: true
            onClicked: { root.authScreen = "login"; root.authError = "" }
        }

        Item { Layout.fillHeight: true }
    }

    // ── SUCCESS SCREEN ──
    // UX #13 — drop the dedicated 5-second success wall. We flash a green
    // check for 900 ms, kick the daemon restart in parallel, then cross-fade
    // straight into the main view.
    Item {
        id: successOverlay
        visible: root.authScreen === "success"
        Layout.fillWidth: true
        Layout.fillHeight: true
        opacity: visible ? 1.0 : 0.0
        Behavior on opacity { NumberAnimation { duration: 350; easing.type: Easing.OutCubic } }

        ColumnLayout {
            anchors.centerIn: parent
            spacing: Kirigami.Units.mediumSpacing

            Kirigami.Icon {
                id: successIcon
                Layout.alignment: Qt.AlignHCenter
                width: 56; height: 56
                source: "dialog-ok"
                color: Kirigami.Theme.positiveTextColor
                scale: 0

                Component.onCompleted: scale = 1.0
                Behavior on scale {
                    NumberAnimation { duration: 400; easing.type: Easing.OutBack; easing.overshoot: 2 }
                }
            }

            PC3.Label {
                Layout.alignment: Qt.AlignHCenter
                text: backend.tr("connected")
                font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 4
                font.weight: Font.Bold
                color: Kirigami.Theme.positiveTextColor
            }
        }

        // Kick the daemon restart immediately — the cross-fade hides the lag.
        Timer {
            interval: 50
            running: root.authScreen === "success"
            onTriggered: restartDs.connectSource("systemctl --user restart linuxicloud-daemon")
        }

        // Short fade, then drop back into the main view.
        Timer {
            interval: 900
            running: root.authScreen === "success"
            onTriggered: {
                root.forceSetup = false
                root.authScreen = "login"
            }
        }

        P5.DataSource {
            id: restartDs
            engine: "executable"
            onNewData: (cmd, data) => {
                disconnectSource(cmd)
            }
        }
    }

    // =================================================================
    // CONTENT — main view after sign-in
    // =================================================================
    QQC2.ScrollView {
        visible: backend.available && !root.setupVisible
        Layout.fillWidth: true
        Layout.fillHeight: true
        QQC2.ScrollBar.horizontal.policy: QQC2.ScrollBar.AlwaysOff
        contentWidth: availableWidth

        ColumnLayout {
            width: parent.width
            spacing: Kirigami.Units.mediumSpacing

            // -- Error box --
            Rectangle {
                visible: backend.lastError.length > 0
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing
                Layout.topMargin: Kirigami.Units.smallSpacing
                implicitHeight: errContent.implicitHeight + Kirigami.Units.mediumSpacing * 2
                radius: 12
                color: Qt.rgba(Kirigami.Theme.negativeTextColor.r, Kirigami.Theme.negativeTextColor.g, Kirigami.Theme.negativeTextColor.b, 0.08)
                border.width: 1
                border.color: Qt.rgba(Kirigami.Theme.negativeTextColor.r, Kirigami.Theme.negativeTextColor.g, Kirigami.Theme.negativeTextColor.b, 0.15)

                RowLayout {
                    id: errContent
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.mediumSpacing
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon { source: "dialog-warning-symbolic"; Layout.preferredWidth: 16; Layout.preferredHeight: 16; color: Kirigami.Theme.negativeTextColor }
                    PC3.Label { text: backend.lastError; wrapMode: Text.WordWrap; Layout.fillWidth: true; font.pixelSize: Kirigami.Theme.smallFont.pixelSize; color: Kirigami.Theme.negativeTextColor }
                }
            }

            // UX #5 — metadata refresh indicator. Shown ONLY while we're
            // actively walking the iCloud tree fetching metadata. Hydration
            // (file content download) is on-demand, not a "first sync" event,
            // so we don't tie this card to hydration counters — it would
            // never reach 100% on accounts with files the user hasn't opened.
            GlassCard {
                id: indexingCard
                visible: backend.status === "refreshing"
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing
                Layout.topMargin: Kirigami.Units.mediumSpacing

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.largeSpacing
                    spacing: Kirigami.Units.smallSpacing

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing

                        PC3.BusyIndicator {
                            Layout.preferredWidth: 16
                            Layout.preferredHeight: 16
                            running: indexingCard.visible
                        }

                        PC3.Label {
                            Layout.fillWidth: true
                            text: backend.tr("indexing")
                            font.pixelSize: Kirigami.Theme.defaultFont.pixelSize
                            font.weight: Font.Bold
                            elide: Text.ElideRight
                        }
                    }

                    PC3.Label {
                        Layout.fillWidth: true
                        text: backend.tr("indexing_sub")
                            .replace("{n}", backend.totalFiles > 0
                                ? backend.totalFiles : "…")
                        font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                        opacity: 0.55
                        wrapMode: Text.WordWrap
                    }
                }
            }

            // -- Storage hero card with horizontal bar --
            GlassCard {
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing
                Layout.topMargin: Kirigami.Units.mediumSpacing

                StorageRing {
                    id: storageWidget
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.largeSpacing
                    usedBytes: backend.storageUsedBytes
                    totalBytes: backend.storageTotalBytes
                    usedHuman: backend.storageUsedHuman
                    totalHuman: backend.storageTotalHuman
                    freeHuman: backend.formatBytes(Math.max(0, backend.storageTotalBytes - backend.storageUsedBytes))
                    syncing: backend.status === "syncing" || backend.status === "refreshing"
                    labelOf:   backend.tr("of")
                    labelUsed: backend.tr("used")
                    labelFree: backend.tr("free")
                }
            }

            // -- Sync activity row + last check --
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing + 4
                Layout.rightMargin: Kirigami.Units.largeSpacing + 4
                Layout.topMargin: Kirigami.Units.smallSpacing
                spacing: 2

                // Activity line
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing

                    Item {
                        // Wrapper so the spinning icon can't drag its row siblings
                        Layout.preferredWidth: 16
                        Layout.preferredHeight: 16

                        Kirigami.Icon {
                            id: activityIcon
                            anchors.fill: parent
                            source: {
                                let s = backend.status;
                                if (s === "error") return "dialog-error";
                                if (s === "auth_required") return "dialog-password";
                                if (s === "refreshing") return "view-refresh";
                                if (s === "syncing") {
                                    if (backend.currentOperation.toLowerCase().indexOf("download") >= 0)
                                        return "go-down";
                                    return "go-up";
                                }
                                return "emblem-ok-symbolic";
                            }
                            color: {
                                let s = backend.status;
                                if (s === "error") return Kirigami.Theme.negativeTextColor;
                                if (s === "auth_required") return Kirigami.Theme.neutralTextColor;
                                if (s === "syncing" || s === "refreshing") return Kirigami.Theme.highlightColor;
                                return Kirigami.Theme.positiveTextColor;
                            }
                            transformOrigin: Item.Center

                            // Spin only the icon while refreshing — never the row.
                            RotationAnimation on rotation {
                                from: 0; to: 360
                                duration: 1200
                                loops: Animation.Infinite
                                running: backend.status === "refreshing"
                            }
                            onSourceChanged: if (backend.status !== "refreshing") rotation = 0
                        }
                    }

                    PC3.Label {
                        Layout.fillWidth: true
                        elide: Text.ElideMiddle
                        font.pixelSize: Kirigami.Theme.defaultFont.pixelSize
                        font.weight: Font.Medium
                        text: {
                            let s = backend.status;
                            if (s === "error") return backend.tr("sync_error");
                            if (s === "auth_required") return backend.tr("sign_in_required");
                            if (s === "refreshing") return backend.tr("refreshing");
                            if (s === "syncing") {
                                if (backend.currentOperation.length > 0) return backend.currentOperation;
                                return backend.tr("syncing");
                            }
                            return backend.tr("up_to_date");
                        }
                    }

                    // Pending count suffix when there's queued work
                    // UX #16 — append "more"/"ещё" so it reads as a label
                    // ("+3 more") instead of a cryptic "+3".
                    PC3.Label {
                        visible: (backend.pendingUpload + backend.pendingDelete) > 1
                                 && backend.status === "syncing"
                        text: "+" + (backend.pendingUpload + backend.pendingDelete - 1)
                              + " " + backend.tr("more_suffix")
                        font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                        font.weight: Font.Bold
                        color: Kirigami.Theme.highlightColor
                        opacity: 0.85
                    }
                }

                // Last check line. UX #17 — use a tick property to force
                // binding re-eval cleanly instead of the old
                // `text = text` self-assignment hack.
                PC3.Label {
                    id: lastCheckLabel
                    property int _tick: 0
                    Layout.fillWidth: true
                    Layout.leftMargin: 16 + Kirigami.Units.smallSpacing
                    text: {
                        // Reference _tick so the binding re-evaluates on every timer fire.
                        lastCheckLabel._tick;
                        let rel = backend.lastSyncTime.length > 0
                            ? backend.relativeTime(backend.lastSyncTime)
                            : backend.tr("never");
                        let abs = backend.formatTime(backend.lastSyncTime);
                        let line = backend.tr("checked") + " " + rel;
                        if (abs.length > 0) line += "  ·  " + abs;
                        return line;
                    }
                    font.pixelSize: Math.round(Kirigami.Theme.smallFont.pixelSize * 0.95)
                    opacity: 0.55

                    Timer {
                        interval: 30000; running: true; repeat: true
                        onTriggered: lastCheckLabel._tick++
                    }
                }
            }

            // -- Action bar (3 buttons) --
            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing
                Layout.topMargin: Kirigami.Units.mediumSpacing
                spacing: Kirigami.Units.smallSpacing

                // UX #4 — Open Folder is what users actually want most of the
                // time; Sync Now is a power-user escape hatch. Swap primacy.
                PC3.Button {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 40
                    icon.name: "folder-open-symbolic"
                    icon.width: 16
                    icon.height: 16
                    text: backend.tr("open_folder")
                    highlighted: true
                    enabled: backend.mountPoint.length > 0
                    onClicked: backend.openMountFolder()
                }

                PC3.Button {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 40
                    icon.name: "view-refresh"
                    icon.width: 16
                    icon.height: 16
                    text: backend.status === "syncing" || backend.status === "refreshing"
                          ? backend.tr("syncing")
                          : backend.tr("sync_now")
                    enabled: backend.available && backend.configured
                             && backend.status !== "syncing"
                             && backend.status !== "refreshing"
                    onClicked: backend.forceSync()
                }

                PC3.Button {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 40
                    icon.name: "configure"
                    icon.width: 16
                    icon.height: 16
                    text: backend.tr("settings")
                    flat: true
                    onClicked: settingsCard.expanded = !settingsCard.expanded
                }
            }

            // -- Trash card (only when there are items) --
            GlassCard {
                id: trashCard
                property var items: {
                    try { return JSON.parse(backend.trashItemsJson); }
                    catch(e) { return []; }
                }
                property bool confirmEmpty: false
                visible: items.length > 0
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.largeSpacing
                    spacing: Kirigami.Units.smallSpacing

                    RowLayout {
                        Layout.fillWidth: true
                        Kirigami.Icon {
                            Layout.preferredWidth: 16
                            Layout.preferredHeight: 16
                            source: "user-trash"
                            color: Kirigami.Theme.neutralTextColor
                        }
                        SectionTitle {
                            text: backend.tr("trash").toUpperCase()
                            Layout.fillWidth: true
                        }
                        PC3.Label {
                            text: trashCard.items.length
                            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                            font.weight: Font.Bold
                            opacity: 0.55
                        }
                    }

                    Repeater {
                        model: trashCard.items.slice(0, 6)

                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing

                            // UX #10 — expose trashed item name to screen
                            // readers as a single logical row.
                            Accessible.role: Accessible.ListItem
                            Accessible.name: backend.tr("trash_row_label")
                                .replace("{name}", modelData.name || "?")

                            Kirigami.Icon {
                                Layout.preferredWidth: 14
                                Layout.preferredHeight: 14
                                source: modelData.type === "folder" ? "folder" : "text-x-generic"
                                opacity: 0.7
                            }
                            PC3.Label {
                                Layout.fillWidth: true
                                text: modelData.name || "?"
                                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                                elide: Text.ElideMiddle
                            }
                            PC3.Label {
                                visible: modelData.type !== "folder" && modelData.size > 0
                                text: backend.formatBytes(modelData.size)
                                font.pixelSize: Math.round(Kirigami.Theme.smallFont.pixelSize * 0.9)
                                opacity: 0.45
                            }
                            PC3.ToolButton {
                                icon.name: "edit-undo"
                                icon.width: 14
                                icon.height: 14
                                display: AbstractButton.IconOnly
                                QQC2.ToolTip.visible: hovered
                                QQC2.ToolTip.text: backend.tr("restore")
                                onClicked: backend.restoreFromTrash(modelData.drivewsid)
                            }
                            PC3.ToolButton {
                                icon.name: "edit-delete-remove"
                                icon.width: 14
                                icon.height: 14
                                display: AbstractButton.IconOnly
                                QQC2.ToolTip.visible: hovered
                                QQC2.ToolTip.text: backend.tr("delete_forever")
                                onClicked: backend.deleteForever(modelData.drivewsid)
                            }
                        }
                    }

                    PC3.Label {
                        visible: trashCard.items.length > 6
                        text: "+" + (trashCard.items.length - 6) + " " + backend.tr("more_suffix")
                        font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                        opacity: 0.4
                        Layout.alignment: Qt.AlignHCenter
                    }

                    // Empty trash button (two-tap confirm). UX #11 — when the
                    // trash holds more than 10 items, the confirmation text
                    // includes the count so the user knows what they're
                    // nuking in one tap.
                    PC3.Button {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        text: {
                            if (!trashCard.confirmEmpty) return backend.tr("empty_trash");
                            if (trashCard.items.length > 10) {
                                return backend.tr("empty_trash_confirm_count")
                                    .replace("{n}", trashCard.items.length);
                            }
                            return backend.tr("confirm_empty_trash");
                        }
                        icon.name: "trash-empty"
                        flat: true
                        onClicked: {
                            if (trashCard.confirmEmpty) {
                                backend.emptyTrash()
                                trashCard.confirmEmpty = false
                            } else {
                                trashCard.confirmEmpty = true
                                emptyTrashResetTimer.restart()
                            }
                        }
                    }
                    Timer {
                        id: emptyTrashResetTimer
                        interval: 3000
                        onTriggered: trashCard.confirmEmpty = false
                    }
                }
            }

            // -- Settings (collapsible) --
            GlassCard {
                id: settingsCard
                property bool expanded: false
                visible: expanded
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.largeSpacing
                    spacing: Kirigami.Units.smallSpacing

                    SectionTitle { text: backend.ru ? "НАСТРОЙКИ" : "SETTINGS" }

                    DetailRow {
                        visible: backend.mountPoint.length > 0
                        icon: "drive-harddisk"
                        label: backend.ru ? "Точка монтирования" : "Mount point"
                        value: backend.mountPoint
                    }

                    DetailRow {
                        icon: "appointment-soon"
                        label: backend.ru ? "Интервал проверки" : "Refresh interval"
                        value: Math.floor(backend.refreshIntervalSeconds / 60) + (backend.ru ? " мин" : " min")
                    }

                    DetailRow {
                        icon: "cloud-upload"
                        label: backend.ru ? "Интервал загрузки" : "Upload interval"
                        value: backend.uploadIntervalSeconds + (backend.ru ? " с" : " s")
                    }

                    Rectangle {
                        Layout.fillWidth: true; height: 1
                        color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.06)
                        Layout.topMargin: 4; Layout.bottomMargin: 4
                    }

                    // Clear cache — buried here, never on top level.
                    PC3.Button {
                        Layout.fillWidth: true
                        text: backend.ru ? "Очистить локальный кэш" : "Clear local cache"
                        icon.name: "edit-clear-history"
                        flat: true
                        onClicked: backend.clearCache()
                    }

                    Rectangle {
                        Layout.fillWidth: true; height: 1
                        color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.06)
                        Layout.topMargin: 8; Layout.bottomMargin: 8
                    }

                    // Apple devices on the account
                    SectionTitle { text: backend.tr("devices").toUpperCase() }

                    Repeater {
                        id: devicesRepeater
                        model: {
                            try { return JSON.parse(backend.pairedDevicesJson); }
                            catch(e) { return []; }
                        }

                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing

                            // UX #8 — prefer the Apple-rendered product photo
                            // (modelLargeImageURL) over a generic system icon.
                            // Falls back to the themed symbolic icon if the
                            // image fails or if the account_devices helper
                            // didn't surface a URL.
                            Item {
                                Layout.preferredWidth: 28
                                Layout.preferredHeight: 28

                                Image {
                                    id: devPhoto
                                    anchors.fill: parent
                                    fillMode: Image.PreserveAspectFit
                                    source: modelData.icon_url || ""
                                    asynchronous: true
                                    cache: true
                                    smooth: true
                                    visible: status === Image.Ready
                                }

                                Kirigami.Icon {
                                    anchors.fill: parent
                                    visible: !devPhoto.visible
                                    source: {
                                        let m = (modelData.model_id || "").toLowerCase();
                                        if (m.indexOf("iphone")  >= 0) return "phone-symbolic";
                                        if (m.indexOf("ipad")    >= 0) return "tablet-symbolic";
                                        if (m.indexOf("watch")   >= 0) return "smartwatch-symbolic";
                                        if (m.indexOf("mac")     >= 0) return "computer-laptop-symbolic";
                                        if (m.indexOf("airpods") >= 0) return "audio-headphones-symbolic";
                                        return "computer-symbolic";
                                    }
                                    color: Kirigami.Theme.highlightColor
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                PC3.Label {
                                    text: modelData.name || (backend.ru ? "Без имени" : "Unnamed")
                                    font.pixelSize: Kirigami.Theme.defaultFont.pixelSize
                                    font.weight: Font.Medium
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                PC3.Label {
                                    text: {
                                        let parts = [];
                                        if (modelData.model && modelData.model.length > 0) parts.push(modelData.model);
                                        if (modelData.os && modelData.os.length > 0) parts.push(modelData.os);
                                        return parts.join(" · ");
                                    }
                                    visible: text.length > 0
                                    font.pixelSize: Math.round(Kirigami.Theme.smallFont.pixelSize * 0.95)
                                    opacity: 0.5
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                            }
                        }
                    }

                    PC3.Label {
                        visible: devicesRepeater.count === 0
                        text: backend.tr("no_devices")
                        font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                        opacity: 0.45
                        Layout.alignment: Qt.AlignHCenter
                        Layout.topMargin: 4
                    }
                }
            }

            // -- Account Card --
            GlassCard {
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.largeSpacing
                Layout.rightMargin: Kirigami.Units.largeSpacing

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.largeSpacing
                    spacing: Kirigami.Units.mediumSpacing

                    SectionTitle { text: backend.ru ? "АККАУНТ" : "ACCOUNT" }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.mediumSpacing

                        Rectangle {
                            Layout.preferredWidth: 40
                            Layout.preferredHeight: 40
                            radius: 20
                            color: Qt.rgba(Kirigami.Theme.highlightColor.r, Kirigami.Theme.highlightColor.g, Kirigami.Theme.highlightColor.b, 0.15)

                            PC3.Label {
                                anchors.centerIn: parent
                                text: backend.accountEmail.length > 0 ? backend.accountEmail.charAt(0).toUpperCase() : "?"
                                font.pixelSize: 18
                                font.weight: Font.Bold
                                color: Kirigami.Theme.highlightColor
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1

                            PC3.Label {
                                text: backend.accountEmail.length > 0
                                    ? backend.accountEmail
                                    : (backend.ru ? "Вошли" : "Signed in")
                                font.pixelSize: Kirigami.Theme.defaultFont.pixelSize
                                font.weight: Font.Bold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            PC3.Label {
                                // UX #15 — "free plan" only when the quota is
                                // exactly 5 GB. Paid plans get a neutral "plan"
                                // suffix and the actual quota number.
                                readonly property bool isFreeTier: backend.storageTotalBytes === 5368709120
                                text: backend.storageTotalHuman + " · " +
                                      (isFreeTier ? backend.tr("free_plan") : backend.tr("plan"))
                                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                                opacity: 0.5
                            }
                        }

                        Kirigami.Icon {
                            Layout.preferredWidth: 18
                            Layout.preferredHeight: 18
                            source: "dialog-ok-apply"
                            color: Kirigami.Theme.positiveTextColor
                            opacity: 0.7
                        }
                    }

                    // Sign Out button (danger-style)
                    Rectangle {
                        id: signOutBtn
                        Layout.fillWidth: true
                        Layout.preferredHeight: soContent.implicitHeight + Kirigami.Units.largeSpacing
                        radius: 10
                        color: soMouse.containsMouse
                            ? Qt.rgba(Kirigami.Theme.negativeTextColor.r, Kirigami.Theme.negativeTextColor.g, Kirigami.Theme.negativeTextColor.b, 0.15)
                            : Qt.rgba(Kirigami.Theme.negativeTextColor.r, Kirigami.Theme.negativeTextColor.g, Kirigami.Theme.negativeTextColor.b, 0.06)
                        border.width: 1
                        border.color: Qt.rgba(Kirigami.Theme.negativeTextColor.r, Kirigami.Theme.negativeTextColor.g, Kirigami.Theme.negativeTextColor.b, soMouse.containsMouse ? 0.3 : 0.15)
                        Behavior on color { ColorAnimation { duration: 150 } }
                        Behavior on border.color { ColorAnimation { duration: 150 } }

                        property bool confirm: false

                        RowLayout {
                            id: soContent
                            anchors.centerIn: parent
                            spacing: Kirigami.Units.smallSpacing

                            Kirigami.Icon {
                                Layout.preferredWidth: 14
                                Layout.preferredHeight: 14
                                source: signOutBtn.confirm ? "dialog-warning-symbolic" : "system-log-out"
                                color: Kirigami.Theme.negativeTextColor
                            }
                            PC3.Label {
                                text: signOutBtn.confirm
                                    ? (backend.ru ? "Нажмите ещё раз для подтверждения" : "Tap again to confirm sign out")
                                    : backend.tr("sign_out")
                                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                                font.weight: Font.Bold
                                color: Kirigami.Theme.negativeTextColor
                            }
                        }

                        MouseArea {
                            id: soMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (signOutBtn.confirm) {
                                    backend.signOut()
                                    signOutBtn.confirm = false
                                } else {
                                    signOutBtn.confirm = true
                                    soResetTimer.restart()
                                }
                            }
                        }

                        Timer {
                            id: soResetTimer
                            interval: 3000
                            onTriggered: signOutBtn.confirm = false
                        }
                    }
                }
            }

            Item { Layout.preferredHeight: Kirigami.Units.largeSpacing }
        }
    }

    // =================================================================
    // COMPONENTS
    // =================================================================

    component GlassCard: Rectangle {
        property color accentColor: "transparent"
        Layout.fillWidth: true
        implicitHeight: children.length > 0 ? children[0].implicitHeight + Kirigami.Units.largeSpacing * 2 : 0
        radius: 12
        color: Qt.rgba(Kirigami.Theme.textColor.r,
                       Kirigami.Theme.textColor.g,
                       Kirigami.Theme.textColor.b, 0.04)
        border.width: 1
        border.color: Qt.rgba(Kirigami.Theme.textColor.r,
                              Kirigami.Theme.textColor.g,
                              Kirigami.Theme.textColor.b, 0.06)
    }

    component SectionTitle: PC3.Label {
        font.pixelSize: Kirigami.Theme.smallFont.pixelSize
        font.weight: Font.Bold
        font.letterSpacing: 0.8
        opacity: 0.45
    }

    component DetailRow: RowLayout {
        property string icon: ""
        property string label: ""
        property string value: ""

        Layout.fillWidth: true
        spacing: Kirigami.Units.mediumSpacing

        Kirigami.Icon {
            visible: parent.icon.length > 0
            source: parent.icon
            Layout.preferredWidth: 14
            Layout.preferredHeight: 14
            opacity: 0.55
        }

        PC3.Label {
            text: parent.label
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            opacity: 0.55
        }

        Item { Layout.fillWidth: true }

        PC3.Label {
            text: parent.value
            font.pixelSize: Kirigami.Theme.smallFont.pixelSize
            font.weight: Font.Medium
            horizontalAlignment: Text.AlignRight
            elide: Text.ElideRight
            Layout.maximumWidth: root.width * 0.5
        }
    }

    component ActionButton: Rectangle {
        property string icon: ""
        property string label: ""
        property bool enabled: true
        signal clicked()

        Layout.fillWidth: true
        implicitHeight: abContent.implicitHeight + Kirigami.Units.largeSpacing * 2
        radius: 10
        color: mouseArea.containsMouse && enabled
            ? Qt.rgba(Kirigami.Theme.highlightColor.r, Kirigami.Theme.highlightColor.g, Kirigami.Theme.highlightColor.b, 0.12)
            : Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.04)
        border.width: 1
        border.color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, mouseArea.containsMouse ? 0.12 : 0.06)
        opacity: enabled ? 1.0 : 0.4

        Behavior on color { ColorAnimation { duration: 150 } }
        Behavior on border.color { ColorAnimation { duration: 150 } }

        ColumnLayout {
            id: abContent
            anchors.centerIn: parent
            spacing: 4

            Kirigami.Icon {
                Layout.alignment: Qt.AlignHCenter
                width: 20; height: 20
                source: parent.parent.icon
                color: mouseArea.containsMouse ? Kirigami.Theme.highlightColor : Kirigami.Theme.textColor
                opacity: mouseArea.containsMouse ? 1.0 : 0.6
                Behavior on color { ColorAnimation { duration: 150 } }
            }

            PC3.Label {
                Layout.alignment: Qt.AlignHCenter
                text: parent.parent.label
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                font.weight: Font.Medium
                opacity: 0.6
            }
        }

        MouseArea {
            id: mouseArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: parent.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: if (parent.enabled) parent.clicked()
            onPressed: parent.scale = 0.95
            onReleased: parent.scale = 1.0
        }

        Behavior on scale { NumberAnimation { duration: 80 } }
    }

    // 2x2 stat card with big number, icon and label
    component StatCard: Rectangle {
        id: statCardRoot
        property string icon: ""
        property string label: ""
        property string value: ""
        property color accent: Kirigami.Theme.highlightColor

        Layout.fillWidth: true
        Layout.preferredHeight: 72
        radius: 12
        color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.04)
        border.width: 1
        border.color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.06)

        RowLayout {
            anchors.fill: parent
            anchors.margins: Kirigami.Units.mediumSpacing
            spacing: Kirigami.Units.mediumSpacing

            Rectangle {
                Layout.preferredWidth: 32
                Layout.preferredHeight: 32
                radius: 8
                color: Qt.rgba(statCardRoot.accent.r, statCardRoot.accent.g, statCardRoot.accent.b, 0.14)

                Kirigami.Icon {
                    anchors.centerIn: parent
                    width: 18; height: 18
                    source: statCardRoot.icon
                    color: statCardRoot.accent
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 0

                PC3.Label {
                    text: statCardRoot.label
                    font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                    font.weight: Font.Medium
                    font.letterSpacing: 0.3
                    opacity: 0.5
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                PC3.Label {
                    text: statCardRoot.value
                    font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 2
                    font.weight: Font.Bold
                    font.letterSpacing: -0.3
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
            }
        }
    }

    // Prominent call-to-action button (filled or outline)
    component PrimaryButton: Rectangle {
        id: pbRoot
        property string icon: ""
        property string label: ""
        property bool primary: true
        property bool enabled: true
        signal clicked()

        radius: 10
        color: {
            if (!pbRoot.enabled) return Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.04);
            if (pbRoot.primary) {
                return pbMouse.containsMouse
                    ? Qt.rgba(Kirigami.Theme.highlightColor.r, Kirigami.Theme.highlightColor.g, Kirigami.Theme.highlightColor.b, 1.0)
                    : Qt.rgba(Kirigami.Theme.highlightColor.r, Kirigami.Theme.highlightColor.g, Kirigami.Theme.highlightColor.b, 0.88);
            }
            return pbMouse.containsMouse
                ? Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.1)
                : Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.05)
        }
        border.width: pbRoot.primary ? 0 : 1
        border.color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, pbMouse.containsMouse ? 0.18 : 0.1)
        opacity: pbRoot.enabled ? 1.0 : 0.45

        Behavior on color { ColorAnimation { duration: 150 } }
        Behavior on scale { NumberAnimation { duration: 80 } }

        RowLayout {
            anchors.centerIn: parent
            spacing: Kirigami.Units.smallSpacing

            Kirigami.Icon {
                Layout.preferredWidth: 16
                Layout.preferredHeight: 16
                source: pbRoot.icon
                color: pbRoot.primary
                    ? Kirigami.Theme.highlightedTextColor
                    : Kirigami.Theme.textColor
            }
            PC3.Label {
                text: pbRoot.label
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                font.weight: Font.Bold
                font.letterSpacing: 0.2
                color: pbRoot.primary
                    ? Kirigami.Theme.highlightedTextColor
                    : Kirigami.Theme.textColor
            }
        }

        MouseArea {
            id: pbMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: pbRoot.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: if (pbRoot.enabled) pbRoot.clicked()
            onPressed: pbRoot.scale = 0.96
            onReleased: pbRoot.scale = 1.0
        }
    }

    // Small pending-counter pill used in sync status card
    component PendingPill: RowLayout {
        id: ppRoot
        property string icon: ""
        property string label: ""
        property int value: 0
        property color accent: Kirigami.Theme.highlightColor

        spacing: 6

        Rectangle {
            Layout.preferredWidth: 20
            Layout.preferredHeight: 20
            radius: 6
            color: Qt.rgba(ppRoot.accent.r, ppRoot.accent.g, ppRoot.accent.b, 0.15)

            Kirigami.Icon {
                anchors.centerIn: parent
                width: 12; height: 12
                source: ppRoot.icon
                color: ppRoot.accent
            }
        }

        ColumnLayout {
            spacing: 0
            PC3.Label {
                text: ppRoot.value
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                font.weight: Font.Bold
                color: ppRoot.accent
            }
            PC3.Label {
                text: ppRoot.label
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize - 1
                opacity: 0.5
            }
        }
    }

    // Recent-file row with type icon, path, action badge, and relative time
    component RecentFileRow: Rectangle {
        id: rfRoot
        property string path: ""
        property string action: ""
        property string time: ""
        signal activated()

        implicitHeight: rfContent.implicitHeight + Kirigami.Units.smallSpacing * 2
        radius: 8
        color: rfMouse.containsMouse
            ? Qt.rgba(Kirigami.Theme.highlightColor.r, Kirigami.Theme.highlightColor.g, Kirigami.Theme.highlightColor.b, 0.08)
            : "transparent"
        Behavior on color { ColorAnimation { duration: 120 } }

        function _basename(p) {
            if (!p) return "";
            let i = p.lastIndexOf("/");
            return i >= 0 ? p.substring(i + 1) : p;
        }
        function _ext(p) {
            let n = _basename(p);
            let i = n.lastIndexOf(".");
            return i >= 0 ? n.substring(i + 1).toLowerCase() : "";
        }
        function _typeIcon(p) {
            let e = _ext(p);
            if (["pdf"].indexOf(e) >= 0) return "application-pdf";
            if (["jpg","jpeg","png","gif","webp","bmp","tiff","heic","svg"].indexOf(e) >= 0) return "image-x-generic";
            if (["mp4","mkv","mov","avi","webm","m4v"].indexOf(e) >= 0) return "video-x-generic";
            if (["mp3","flac","wav","m4a","ogg","aac"].indexOf(e) >= 0) return "audio-x-generic";
            if (["doc","docx","odt","rtf"].indexOf(e) >= 0) return "x-office-document";
            if (["xls","xlsx","ods","csv"].indexOf(e) >= 0) return "x-office-spreadsheet";
            if (["ppt","pptx","odp","key"].indexOf(e) >= 0) return "x-office-presentation";
            if (["zip","tar","gz","bz2","xz","7z","rar"].indexOf(e) >= 0) return "package-x-generic";
            if (["txt","md","log"].indexOf(e) >= 0) return "text-x-generic";
            if (["py","js","ts","cpp","c","h","rs","go","java","qml"].indexOf(e) >= 0) return "text-x-script";
            if (e === "") return "folder";
            return "text-x-generic";
        }
        function _actionLabel(a) {
            if (a === "upload") return "uploaded";
            if (a === "download") return "cached";
            if (a === "delete") return "deleted";
            return a;
        }
        function _actionColor(a) {
            if (a === "upload") return Kirigami.Theme.highlightColor;
            if (a === "download") return Kirigami.Theme.positiveTextColor;
            if (a === "delete") return Kirigami.Theme.negativeTextColor;
            return Kirigami.Theme.neutralTextColor;
        }

        RowLayout {
            id: rfContent
            anchors.fill: parent
            anchors.leftMargin: Kirigami.Units.smallSpacing
            anchors.rightMargin: Kirigami.Units.smallSpacing
            anchors.topMargin: Kirigami.Units.smallSpacing
            anchors.bottomMargin: Kirigami.Units.smallSpacing
            spacing: Kirigami.Units.mediumSpacing

            Rectangle {
                Layout.preferredWidth: 26
                Layout.preferredHeight: 26
                radius: 6
                color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.06)

                Kirigami.Icon {
                    anchors.centerIn: parent
                    width: 16; height: 16
                    source: rfRoot._typeIcon(rfRoot.path)
                    opacity: 0.75
                }
            }

            PC3.Label {
                text: rfRoot._basename(rfRoot.path)
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                font.weight: Font.Medium
                elide: Text.ElideMiddle
                Layout.fillWidth: true
            }

            // Action badge
            Rectangle {
                implicitWidth: badgeLabel.implicitWidth + 10
                implicitHeight: badgeLabel.implicitHeight + 4
                radius: height / 2
                color: Qt.rgba(rfRoot._actionColor(rfRoot.action).r,
                               rfRoot._actionColor(rfRoot.action).g,
                               rfRoot._actionColor(rfRoot.action).b, 0.14)

                PC3.Label {
                    id: badgeLabel
                    anchors.centerIn: parent
                    text: rfRoot._actionLabel(rfRoot.action)
                    font.pixelSize: Kirigami.Theme.smallFont.pixelSize - 1
                    font.weight: Font.Bold
                    font.letterSpacing: 0.3
                    color: rfRoot._actionColor(rfRoot.action)
                }
            }

            PC3.Label {
                text: backend.relativeTime(rfRoot.time)
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                opacity: 0.4
                Layout.preferredWidth: Math.max(40, implicitWidth)
                horizontalAlignment: Text.AlignRight
            }
        }

        MouseArea {
            id: rfMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: rfRoot.activated()
        }
    }
}

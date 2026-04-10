import QtQuick
import org.kde.plasma.plasma5support as P5

// -----------------------------------------------------------------------------
// TODO(H4 — follow-ups): Polling still shells out to `gdbus` every 2 s because
// plasma5support.DataSource is the only zero-dependency way to talk D-Bus from
// QML. A proper fix is a small C++ QML plugin exposing a Manager singleton.
// See docs/architecture-followups.md H4 for the full plan.
// -----------------------------------------------------------------------------
// TODO(H5 — follow-ups): Imperative methods (ForceSync, EmptyTrash, …) return
// `'ok'` immediately from the adaptor without actually waiting on the
// underlying async operation. The plasmoid never observes real success or
// failure of a user action. A real fix requires setDelayedReply() in the
// adaptor and plumbing the async result back. Until then the UI relies on
// property-polling to detect state changes. See docs/architecture-followups.md.
// -----------------------------------------------------------------------------

QtObject {
    id: root

    // Connection
    property bool available: false
    property bool connected: false
    property string status: "unknown"
    property string accountEmail: ""
    property string mountPoint: ""

    // File counts
    property int totalFiles: 0
    property int totalFolders: 0
    property int pendingUpload: 0
    property int pendingDownload: 0
    property int pendingDelete: 0

    // Hydration
    property int hydrationTotal: 0
    property int hydrationCompleted: 0
    property int hydrationPercent: 100

    // Storage
    property real storageUsedBytes: 0
    property string storageUsedHuman: ""
    // iCloud free tier default; replaced once daemon publishes TotalStorageBytes.
    property real storageTotalBytes: 5368709120
    property string storageTotalHuman: "5 GB"

    // i18n — true when system locale is Russian
    readonly property bool ru: Qt.locale().name.indexOf("ru") === 0

    // Sync state
    property string lastSyncTime: ""
    property string nextRefreshTime: ""
    property int refreshIntervalSeconds: 300
    property int uploadIntervalSeconds: 30
    property string warmupMode: "background"
    property string currentOperation: ""
    property string lastError: ""
    property string recentChangesJson: "[]"
    property string daemonVersion: ""
    property bool configured: false
    property string configPath: ""
    property string authStatus: "not_authenticated"
    property string authError: ""

    // Trash
    property string trashItemsJson: "[]"
    property int trashCount: 0

    // Paired Apple devices on the account
    property string pairedDevicesJson: "[]"

    // Auth result from last call (set by _authDs)
    property string lastAuthResult: ""

    property int _seq: 0

    property var _pollDs: P5.DataSource {
        engine: "executable"
        onNewData: (cmd, data) => {
            disconnectSource(cmd)
            _parse(data.stdout)
        }
    }

    property var _cmdDs: P5.DataSource {
        engine: "executable"
        onNewData: (cmd, data) => {
            disconnectSource(cmd)
            _poll()
        }
    }

    property var _timer: Timer {
        interval: 2000
        running: true
        repeat: true
        triggeredOnStart: true
        onTriggered: _poll()
    }

    function _poll() {
        _seq++
        const cmd = "gdbus call --session -d me.linuxicloud "
            + "-o /me/linuxicloud "
            + "-m org.freedesktop.DBus.Properties.GetAll "
            + "me.linuxicloud.Manager #" + _seq
        _pollDs.connectSource(cmd)
    }

    function _call(method, arg) {
        _seq++
        const a = arg !== undefined ? " " + arg : ""
        const cmd = "gdbus call --session -d me.linuxicloud "
            + "-o /me/linuxicloud "
            + "-m me.linuxicloud.Manager." + method + a + " #" + _seq
        _cmdDs.connectSource(cmd)
    }

    function forceSync()           { _call("ForceSync") }
    function openMountFolder()     { _call("OpenMountFolder") }
    function clearCache()          { _call("ClearCache") }
    function requestReauth()       { _call("RequestReauth") }
    function setWarmupMode(m)      { _call("SetWarmupMode", "'" + m + "'") }
    function setRefreshInterval(s) { _call("SetRefreshInterval", s) }
    function setUploadInterval(s)  { _call("SetUploadInterval", s) }
    function saveConfig(user, pass) { _call("SaveConfig", "'" + user + "' '" + pass + "'") }

    // Sign out: remove config + cookies, then restart daemon so it re-enters standby.
    // Uses shell because there's no SignOut D-Bus method on the daemon yet.
    function signOut() {
        _seq++
        const cmd = "sh -c 'rm -rf ~/.config/icloud-linux/config.json ~/.config/icloud-linux/cookies && systemctl --user restart linuxicloud-daemon' #" + _seq
        _cmdDs.connectSource(cmd)
    }

    // Start the systemd user daemon when the plasmoid shows "Daemon not running".
    function startDaemon() {
        _seq++
        const cmd = "systemctl --user start linuxicloud-daemon #" + _seq
        _cmdDs.connectSource(cmd)
    }

    function openUrl(url) {
        _seq++
        const cmd = "xdg-open '" + url.replace(/'/g, "'\\''") + "' #" + _seq
        _cmdDs.connectSource(cmd)
    }

    // Auth flow — uses separate DataSource for blocking calls
    property var _authDs: P5.DataSource {
        engine: "executable"
        onNewData: (cmd, data) => {
            disconnectSource(cmd)
            let out = data.stdout || ""
            // gdbus returns: ('some_value',) — extract between first (' and ',)
            // Use greedy match to handle single quotes inside the value
            let start = out.indexOf("('")
            let end = out.lastIndexOf("',)")
            if (start >= 0 && end > start) {
                lastAuthResult = out.substring(start + 2, end)
            } else {
                lastAuthResult = "error:parse_failed"
            }
            Qt.callLater(_poll)
        }
    }

    function authStart(email, password) {
        _seq++
        // Base64 encode credentials to avoid shell escaping issues
        let cmd = "gdbus call --session -d me.linuxicloud -o /me/linuxicloud "
            + "-m me.linuxicloud.Manager.AuthStart "
            + "'" + email.replace(/'/g, "'\\''") + "' "
            + "'" + password.replace(/'/g, "'\\''") + "' #" + _seq
        lastAuthResult = ""
        _authDs.connectSource(cmd)
    }

    function submit2FA(code) {
        _seq++
        let cmd = "gdbus call --session -d me.linuxicloud -o /me/linuxicloud "
            + "-m me.linuxicloud.Manager.Submit2FA "
            + "'" + code + "' #" + _seq
        lastAuthResult = ""
        _authDs.connectSource(cmd)
    }

    function formatBytes(bytes) {
        if (bytes < 1024) return bytes + " B";
        const KB = ru ? "КБ" : "KB";
        const MB = ru ? "МБ" : "MB";
        const GB = ru ? "ГБ" : "GB";
        if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + " " + KB;
        if (bytes < 1024 * 1024 * 1024) return (bytes / (1024 * 1024)).toFixed(1) + " " + MB;
        return (bytes / (1024 * 1024 * 1024)).toFixed(2) + " " + GB;
    }

    function relativeTime(iso) {
        if (!iso || iso.length === 0) return ru ? "никогда" : "never";
        let then = new Date(iso);
        let now = new Date();
        let diff = Math.floor((now - then) / 1000);
        if (diff < 0) diff = 0;
        if (ru) {
            if (diff < 60)    return "только что";
            if (diff < 3600)  return Math.floor(diff / 60)    + " мин назад";
            if (diff < 86400) return Math.floor(diff / 3600)  + " ч назад";
            return Math.floor(diff / 86400) + " дн назад";
        } else {
            if (diff < 60)    return "just now";
            if (diff < 3600)  return Math.floor(diff / 60)    + "m ago";
            if (diff < 86400) return Math.floor(diff / 3600)  + "h ago";
            return Math.floor(diff / 86400) + "d ago";
        }
    }

    // Localized clock — HH:mm of given ISO timestamp.
    function formatTime(iso) {
        if (!iso || iso.length === 0) return "";
        let d = new Date(iso);
        if (isNaN(d.getTime())) return "";
        let h = d.getHours();
        let m = d.getMinutes();
        return (h < 10 ? "0" : "") + h + ":" + (m < 10 ? "0" : "") + m;
    }

    // Centralized translation table for short UI strings.
    function tr(key) {
        const en = {
            up_to_date: "Up to date",
            uploading: "Uploading",
            downloading: "Downloading",
            refreshing: "Refreshing metadata",
            sync_error: "Sync error",
            sign_in_required: "Sign-in required",
            syncing: "Syncing…",
            sync_now: "Sync Now",
            open_folder: "Open Folder",
            settings: "Settings",
            of: "of",
            used: "Used",
            free: "Free",
            checked: "Checked",
            never: "never",
            account: "Account",
            sign_out: "Sign Out",
            sync_status: "Sync status",
            storage: "Storage",
            trash: "Trash",
            trash_empty: "Trash is empty",
            restore: "Restore",
            delete_forever: "Delete forever",
            empty_trash: "Empty trash",
            confirm_empty_trash: "Tap again to empty trash",
            devices: "Apple devices",
            no_devices: "No devices",
            daemon_not_running: "Daemon not running",
            start_daemon: "Start Daemon",
            more_suffix: "more",
            free_plan: "free plan",
            plan: "plan",
            empty_trash_confirm_count: "Tap again to empty {n} items",
            signing_in: "Signing in…",
            two_factor_title: "Two-Factor Authentication",
            two_factor_hint: "Enter the 6-digit code sent\nto your Apple devices",
            verify_code: "Verify Code",
            back_to_sign_in: "Back to Sign In",
            sign_in: "Sign In",
            sign_in_subtitle: "Sign in with your Apple ID",
            connected: "Connected!",
            indexing: "Indexing your iCloud Drive",
            indexing_sub: "First sync — fetching metadata for {n} items",
            trash_row_label: "{name}, in trash",
        };
        const ruT = {
            daemon_not_running: "Демон не запущен",
            start_daemon: "Запустить демон",
            more_suffix: "ещё",
            free_plan: "бесплатный план",
            plan: "план",
            empty_trash_confirm_count: "Нажмите ещё раз — будет удалено {n}",
            signing_in: "Вход…",
            two_factor_title: "Двухфакторная проверка",
            two_factor_hint: "Введите 6-значный код,\nотправленный на ваши устройства",
            verify_code: "Подтвердить",
            back_to_sign_in: "Назад ко входу",
            sign_in: "Войти",
            sign_in_subtitle: "Войдите с Apple ID",
            connected: "Готово!",
            indexing: "Индексируем iCloud Drive",
            indexing_sub: "Первая синхронизация — обрабатываем {n} элементов",
            trash_row_label: "{name}, в корзине",
            up_to_date: "Синхронизировано",
            uploading: "Загрузка",
            downloading: "Скачивание",
            refreshing: "Обновление метаданных",
            sync_error: "Ошибка синхронизации",
            sign_in_required: "Требуется вход",
            syncing: "Синхронизация…",
            sync_now: "Синхронизировать",
            open_folder: "Открыть папку",
            settings: "Настройки",
            of: "из",
            used: "Занято",
            free: "Свободно",
            checked: "Проверено",
            never: "никогда",
            account: "Аккаунт",
            sign_out: "Выйти",
            sync_status: "Статус синхронизации",
            storage: "Хранилище",
            trash: "Корзина",
            trash_empty: "Корзина пуста",
            restore: "Восстановить",
            delete_forever: "Удалить навсегда",
            empty_trash: "Очистить корзину",
            confirm_empty_trash: "Нажмите ещё раз для очистки",
            devices: "Устройства Apple",
            no_devices: "Нет устройств",
        };
        return (ru ? ruT : en)[key] || key;
    }

    function _parse(stdout) {
        if (!stdout || stdout.indexOf("(") === -1) {
            available = false
            return
        }
        available = true

        let re = /('([^']+)':\s*<([^>]*)>)/g
        let m
        let props = {}
        while ((m = re.exec(stdout)) !== null) {
            let key = m[2]
            let raw = m[3]
            let val
            if (raw === "true") val = true
            else if (raw === "false") val = false
            else if (raw.startsWith("'")) val = raw.slice(1, -1)
            else if (raw.startsWith("int64 ")) val = parseInt(raw.replace("int64 ", ""))
            else if (raw.startsWith("int32 ")) val = parseInt(raw.replace("int32 ", ""))
            else if (raw.startsWith("uint32 ")) val = parseInt(raw.replace("uint32 ", ""))
            else if (!isNaN(raw)) val = Number(raw)
            else val = raw
            props[key] = val
        }

        function v(key, def) { return props[key] !== undefined ? props[key] : def }

        status                 = v("Status", "unknown")
        connected              = v("Connected", false)
        accountEmail           = v("AccountEmail", "")
        mountPoint             = v("MountPoint", "")
        totalFiles             = v("TotalFiles", 0)
        totalFolders           = v("TotalFolders", 0)
        pendingUpload          = v("PendingUpload", 0)
        pendingDownload        = v("PendingDownload", 0)
        pendingDelete          = v("PendingDelete", 0)
        hydrationTotal         = v("HydrationTotal", 0)
        hydrationCompleted     = v("HydrationCompleted", 0)
        hydrationPercent       = v("HydrationPercent", 100)
        storageUsedBytes       = v("StorageUsedBytes", 0)
        storageUsedHuman       = formatBytes(storageUsedBytes)
        storageTotalBytes      = v("StorageTotalBytes", 5368709120)
        storageTotalHuman      = formatBytes(storageTotalBytes)
        lastSyncTime           = v("LastSyncTime", "")
        nextRefreshTime        = v("NextRefreshTime", "")
        refreshIntervalSeconds = v("RefreshIntervalSeconds", 300)
        uploadIntervalSeconds  = v("UploadIntervalSeconds", 30)
        warmupMode             = v("WarmupMode", "background")
        currentOperation       = v("CurrentOperation", "")
        lastError              = v("LastError", "")
        recentChangesJson      = v("RecentChanges", "[]")
        daemonVersion          = v("DaemonVersion", "")
        configured             = v("Configured", false)
        configPath             = v("ConfigPath", "")
        authStatus             = v("AuthStatus", "not_authenticated")
        authError              = v("AuthError", "")
        trashItemsJson         = v("TrashItems", "[]")
        trashCount             = v("TrashCount", 0)
        pairedDevicesJson      = v("PairedDevices", "[]")
    }

    function restoreFromTrash(id) { _call("RestoreFromTrash", "'" + id + "'") }
    function deleteForever(id)    { _call("DeleteForever", "'" + id + "'") }
    function emptyTrash()          { _call("EmptyTrash") }
    function refreshTrash()        { _call("RefreshTrash") }
    function refreshDevices()      { _call("RefreshDevices") }
}

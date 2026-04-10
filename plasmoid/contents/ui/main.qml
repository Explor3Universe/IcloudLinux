import QtQuick
import org.kde.plasma.plasmoid
import org.kde.plasma.core as PlasmaCore

PlasmoidItem {
    id: root

    property alias backend: _backend
    DbusBackend { id: _backend }

    Plasmoid.status: _backend.available
        ? PlasmaCore.Types.ActiveStatus
        : PlasmaCore.Types.PassiveStatus

    Plasmoid.icon: "folder-cloud"

    toolTipMainText: "iCloud Drive"
    toolTipSubText: {
        if (!_backend.available) return _backend.ru ? "Демон не запущен" : "Daemon not running";
        let parts = [];
        // Localized status word
        let s = _backend.status;
        let st = s;
        if (_backend.ru) {
            st = ({idle:"В норме", syncing:"Загрузка", refreshing:"Проверка",
                   error:"Ошибка", auth_required:"Требуется вход",
                   initializing:"Запуск"})[s] || s;
        } else {
            st = s.charAt(0).toUpperCase() + s.slice(1);
        }
        parts.push(st);
        if (_backend.storageUsedHuman.length > 0)
            parts.push(_backend.storageUsedHuman + " / " + _backend.storageTotalHuman);
        if (_backend.pendingUpload > 0)
            parts.push(_backend.pendingUpload + (_backend.ru ? " ожидают загрузки" : " pending upload"));
        return parts.join(" \u00b7 ");
    }

    // Badge shows ONLY actual pending uploads (not "files not yet cached")
    // Badge removed per design — the status dot inside CompactRepresentation
    // already conveys idle/syncing/error and we explicitly don't want numeric
    // counts (files, pending) on the tray icon.
    badgeText: ""

    compactRepresentation: CompactRepresentation { backend: root.backend }
    fullRepresentation: FullRepresentation { backend: root.backend }
}

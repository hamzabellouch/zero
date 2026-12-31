#pragma once

#include <QMainWindow>
#include <QTableWidget>
#include <QLineEdit>
#include <QLabel>
#include <QTimer>
#include <QMenuBar>
#include <QMenu>
#include <QAction>
#include <QHeaderView>
#include <QKeyEvent>
#include <QHash>
#include <QIcon>
#include <memory>
#include <vector>
#include "../../platform/app_scanner.h"
#include "../../platform/process_engine.h"
#include "../../platform/leftover_cleaner.h"

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override = default;

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;

private slots:
    void onRefresh();
    void onFilterChanged(const QString &text);
    void onSwitchToDesktopApps();
    void onSwitchToProcesses();
    void onUpdateProcesses();
    void onTableDoubleClicked(int row, int column);
    void onContextMenu(const QPoint &pos);
    void onHeaderClicked(int logicalIndex);
    void onUninstallSelected();
    void onForceRemoveSelected();
    void onScanLeftoversSelected();
    void onOpenAppFolder();
    void onSearchAppOnline();
    void onEndTask();
    void onOpenProcessLocation();
    void onShowProcessProperties();
    void onSearchProcessOnline();
    void onExportHtml();
    void onExportCsv();
    void onExportTxt();
    void onCheckUpdates();
    void onAbout();

private:
    enum class ViewMode { DesktopApps, Processes };
    ViewMode m_currentMode = ViewMode::DesktopApps;

    std::unique_ptr<ZeroCore::IAppScanner> m_scanner;
    std::unique_ptr<ZeroCore::IProcessEngine> m_procEngine;
    std::unique_ptr<ZeroCore::ILeftoverCleaner> m_cleaner;

    std::vector<ZeroCore::AppInfo> m_apps;
    std::vector<ZeroCore::ProcessInfo> m_procs;
    ZeroCore::SystemStats m_sysStats;

    QTableWidget *m_table = nullptr;
    QWidget *m_bottomBar = nullptr;
    QLineEdit *m_searchEdit = nullptr;
    QLabel *m_statusLabel = nullptr;
    QTimer *m_timer = nullptr;

    QMenu *m_menuFile = nullptr;
    QMenu *m_menuAction = nullptr;
    QMenu *m_menuView = nullptr;
    QMenu *m_menuSettings = nullptr;
    QMenu *m_menuHelp = nullptr;
    QAction *m_actionExportHtml = nullptr;
    QAction *m_actionExportCsv = nullptr;
    QAction *m_actionExportTxt = nullptr;
    QAction *m_actionExit = nullptr;
    QAction *m_actionRefreshView = nullptr;
    QAction *m_actionCheckUpdates = nullptr;
    QAction *m_actionAbout = nullptr;
    QAction *m_actionDesktop = nullptr;
    QAction *m_actionProcesses = nullptr;
    QAction *m_actionDark = nullptr;
    QAction *m_actionLight = nullptr;
    QAction *m_actionCompact = nullptr;
    QAction *m_actionNormal = nullptr;
    QAction *m_actionLarge = nullptr;
    QAction *m_actionLangEn = nullptr;
    QAction *m_actionLangAr = nullptr;
    QAction *m_actionLangFr = nullptr;

    enum class AppLanguage { English = 0, Arabic = 1, French = 2 };
    AppLanguage m_language = AppLanguage::English;

    bool m_isDarkMode = true;
    int m_rowSizeMode = 0; // Default: Compact Cards (matches Windows)
    int m_appSortColumn = 0;
    bool m_appSortAscending = true;
    int m_procSortColumn = 1; // Default: CPU descending
    bool m_procSortAscending = false;

    mutable QHash<QString, QIcon> m_iconCache;
    mutable QHash<QString, QString> m_linuxExeIconMap;

    void setupUi();
    void rebuildActionMenu();
    void applyDarkTheme();
    void applyLightTheme();
    void setRowSizeMode(int mode);
    void setLanguage(AppLanguage lang, bool persist = true);
    QString trText(const char *en, const char *ar, const char *fr) const;
    QString formatLeftoverType(ZeroCore::LeftoverType type) const;
    QString settingsIniPath() const;
    void loadSettings();
    void saveSettings();
    void sortApps();
    void sortProcesses();
    void loadApps();
    void loadProcesses();
    void updateProcessHeaders();
    void updateStatusBarText();
    int getSelectedIndex() const;
    void rebuildLinuxExeIconMap();
    QIcon resolveLinuxIconName(const QString &iconName) const;
    QIcon resolveAppIcon(const ZeroCore::AppInfo &app) const;
    QIcon resolveProcessIcon(const ZeroCore::ProcessInfo &proc) const;
    void showLeftoversDialog(const ZeroCore::AppInfo &app);
    int currentIconSize() const;
    int currentRowHeight() const;
};

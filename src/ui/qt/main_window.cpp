#include "main_window.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QDesktopServices>
#include <QUrl>
#include <QUrlQuery>
#include <QFileInfo>
#include <QFileIconProvider>
#include <QFileDialog>
#include <QFile>
#include <QDir>
#include <QSettings>
#include <QDialog>
#include <QFrame>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QCursor>
#include <QDateTime>
#include <QShortcut>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <cwctype>

namespace {
    const char *APP_VERSION_STR = "0.1.1-beta";
    const char *GITHUB_API_LATEST = "https://api.github.com/repos/hamzabellouch/zero/releases/latest";
    const char *GITHUB_RELEASES_URL = "https://github.com/hamzabellouch/zero/releases";

    struct SemVer {
        int major = 0;
        int minor = 0;
        int patch = 0;
        bool isPrerelease = false;
        int prereleaseNum = 0;
    };

    SemVer parseVersion(const QString &raw) {
        SemVer v;
        QString s = raw.trimmed();
        if (s.startsWith('v', Qt::CaseInsensitive)) s = s.mid(1);
        QStringList parts = s.split('-');
        QStringList nums = parts[0].split('.');
        if (nums.size() > 0) v.major = nums[0].toInt();
        if (nums.size() > 1) v.minor = nums[1].toInt();
        if (nums.size() > 2) v.patch = nums[2].toInt();
        if (parts.size() > 1) {
            v.isPrerelease = true;
            QRegularExpression re("(\\d+)");
            QRegularExpressionMatch m = re.match(parts[1]);
            if (m.hasMatch()) v.prereleaseNum = m.captured(1).toInt();
        }
        return v;
    }

    bool isRemoteNewer(const SemVer &remote, const SemVer &local) {
        if (remote.major != local.major) return remote.major > local.major;
        if (remote.minor != local.minor) return remote.minor > local.minor;
        if (remote.patch != local.patch) return remote.patch > local.patch;
        if (local.isPrerelease && !remote.isPrerelease) return true;
        if (!local.isPrerelease && remote.isPrerelease) return false;
        if (local.isPrerelease && remote.isPrerelease) return remote.prereleaseNum > local.prereleaseNum;
        return false;
    }

    QString formatCsvField(const QString &value) {
        QString out = value;
        out.replace('"', "\"\"");
        return "\"" + out + "\"";
    }

    QString formatLeftoverType(ZeroCore::LeftoverType type) {
        switch (type) {
        case ZeroCore::LeftoverType::Folder:        return QObject::tr("Folder");
        case ZeroCore::LeftoverType::File:          return QObject::tr("File");
        case ZeroCore::LeftoverType::RegistryKey:   return QObject::tr("Registry Key");
        case ZeroCore::LeftoverType::Configuration: return QObject::tr("Config");
        }
        return QObject::tr("Item");
    }

    QString formatBytes(uint64_t bytes) {
        return QString::fromStdWString(ZeroCore::IProcessEngine::FormatMemory(bytes));
    }

    QString openFolderPathForApp(const ZeroCore::AppInfo &app) {
        QString loc = QString::fromStdWString(app.installLocation);
        if (loc.isEmpty()) return QString();
        QFileInfo fi(loc);
        if (fi.isDir()) return fi.absoluteFilePath();
        return fi.absolutePath();
    }
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("Zero"));
    resize(1120, 700);
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        const QRect avail = screen->availableGeometry();
        move(avail.x() + (avail.width() - width()) / 2,
             avail.y() + (avail.height() - height()) / 2);
    }

    m_scanner = ZeroCore::IAppScanner::CreatePlatformScanner();
    m_procEngine = ZeroCore::IProcessEngine::CreatePlatformEngine();
    m_cleaner = ZeroCore::ILeftoverCleaner::CreatePlatformCleaner();

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &MainWindow::onUpdateProcesses);

    loadSettings();
    setupUi();
    if (m_isDarkMode) applyDarkTheme();
    else applyLightTheme();
    setRowSizeMode(m_rowSizeMode);
    setLanguage(m_language, false);

    onSwitchToDesktopApps();
}

QString MainWindow::trText(const char *en, const char *ar, const char *fr) const {
    if (m_language == AppLanguage::Arabic) return QString::fromUtf8(ar);
    if (m_language == AppLanguage::French) return QString::fromUtf8(fr);
    return QString::fromUtf8(en);
}

QString MainWindow::settingsIniPath() const {
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("Zero.ini"));
}

void MainWindow::loadSettings() {
    m_isDarkMode = true;
    m_rowSizeMode = 0;
    m_language = AppLanguage::English;
    const QString ini = settingsIniPath();
    if (QFileInfo::exists(ini)) {
        QSettings s(ini, QSettings::IniFormat);
        m_isDarkMode = s.value(QStringLiteral("Settings/DarkMode"), 1).toInt() != 0;
        int sz = s.value(QStringLiteral("Settings/RowSizeMode"), 0).toInt();
        if (sz >= 0 && sz <= 2) m_rowSizeMode = sz;
        const QString lang = s.value(QStringLiteral("Settings/Language"), QStringLiteral("en")).toString().toLower();
        if (lang == QStringLiteral("ar")) m_language = AppLanguage::Arabic;
        else if (lang == QStringLiteral("fr")) m_language = AppLanguage::French;
        else m_language = AppLanguage::English;
    }
}

void MainWindow::saveSettings() {
    const QString ini = settingsIniPath();
    QSettings s(ini, QSettings::IniFormat);
    s.setValue(QStringLiteral("Settings/DarkMode"), m_isDarkMode ? 1 : 0);
    s.setValue(QStringLiteral("Settings/RowSizeMode"), m_rowSizeMode);
    const QString langCode = (m_language == AppLanguage::Arabic) ? QStringLiteral("ar")
                           : (m_language == AppLanguage::French) ? QStringLiteral("fr")
                           : QStringLiteral("en");
    s.setValue(QStringLiteral("Settings/Language"), langCode);
    s.sync();
}

void MainWindow::setLanguage(AppLanguage lang, bool persist) {
    m_language = lang;
    if (persist) saveSettings();

    // Native full RTL mirroring for Arabic (menus, table columns, headers, search bar, dialogs)
    const Qt::LayoutDirection dir = (lang == AppLanguage::Arabic) ? Qt::RightToLeft : Qt::LeftToRight;
    qApp->setLayoutDirection(dir);
    setLayoutDirection(dir);

    if (m_actionLangEn) m_actionLangEn->setChecked(lang == AppLanguage::English);
    if (m_actionLangAr) m_actionLangAr->setChecked(lang == AppLanguage::Arabic);
    if (m_actionLangFr) m_actionLangFr->setChecked(lang == AppLanguage::French);

    if (m_menuFile)     m_menuFile->setTitle(trText("&File", "ملف", "&Fichier"));
    if (m_menuAction)   m_menuAction->setTitle(trText("&Action", "إجراء", "&Action"));
    if (m_menuView)     m_menuView->setTitle(trText("&View", "عرض", "&Affichage"));
    if (m_menuSettings) m_menuSettings->setTitle(trText("&Settings", "إعدادات", "&Paramètres"));
    if (m_menuHelp)     m_menuHelp->setTitle(trText("&Help", "مساعدة", "&Aide"));

    if (m_actionExportHtml) m_actionExportHtml->setText(trText("Export to &HTML...", "تصدير إلى HTML...", "Exporter en &HTML..."));
    if (m_actionExportCsv)  m_actionExportCsv->setText(trText("Export to &CSV...", "تصدير إلى CSV...", "Exporter en &CSV..."));
    if (m_actionExportTxt)  m_actionExportTxt->setText(trText("Export to &TXT...", "تصدير إلى TXT...", "Exporter en &TXT..."));
    if (m_actionExit)       m_actionExit->setText(trText("E&xit", "خروج", "&Quitter"));

    if (m_actionDesktop)     m_actionDesktop->setText(trText("&Desktop Apps", "تطبيقات سطح المكتب", "Applications de &bureau"));
    if (m_actionStore)       m_actionStore->setText(trText("System / &Store Apps", "تطبيقات النظام / المتجر", "Applications Système / &Store"));
    if (m_actionProcesses)   m_actionProcesses->setText(trText("&Processes", "العمليات", "&Processus"));
    if (m_actionRefreshView) m_actionRefreshView->setText(trText("&Refresh", "تحديث", "&Actualiser"));

    if (m_actionDark)    m_actionDark->setText(trText("&Dark Mode", "الوضع الداكن", "Mode &sombre"));
    if (m_actionLight)   m_actionLight->setText(trText("&Light Mode", "الوضع الفاتح", "Mode &clair"));
    if (m_actionCompact) m_actionCompact->setText(trText("&Compact Cards (Small)", "صفوف مضغوطة (صغير)", "Cartes &compactes (Petit)"));
    if (m_actionNormal)  m_actionNormal->setText(trText("&Normal Cards (Medium)", "صفوف عادية (متوسط)", "Cartes &normales (Moyen)"));
    if (m_actionLarge)   m_actionLarge->setText(trText("&Large Cards (Expanded)", "صفوف كبيرة (موسّع)", "Cartes &grandes (Étendu)"));

    if (m_actionCheckUpdates) m_actionCheckUpdates->setText(trText("&Check for Updates...", "التحقق من التحديثات...", "&Vérifier les mises à jour..."));
    if (m_actionAbout)        m_actionAbout->setText(trText("&About Zero...", "حول Zero...", "À &propos de Zero..."));

    if (m_searchEdit) {
        m_searchEdit->setPlaceholderText(m_currentMode == ViewMode::Processes
            ? trText("Type to find a process", "ابحث عن عملية...", "Rechercher un processus...")
            : trText("Type to find a program", "ابحث عن برنامج...", "Rechercher un programme..."));
    }

    if (m_table) {
        if (m_currentMode == ViewMode::Processes) {
            updateProcessHeaders();
        } else {
            auto arrow = [&](int col) -> QString {
                if (m_appSortColumn != col) return QString();
                return m_appSortAscending ? QStringLiteral("  \u25B4") : QStringLiteral("  \u25BE");
            };
            m_table->setHorizontalHeaderLabels({
                trText("Program Name", "اسم البرنامج", "Nom du programme") + arrow(0),
                trText("Size", "الحجم", "Taille") + arrow(1),
                (m_currentMode == ViewMode::StoreApps ? trText("Version", "الإصدار", "Version")
                                                      : trText("Version / Date", "الإصدار / التاريخ", "Version / Date")) + arrow(2)
            });
        }
    }
    updateStatusBarText();
}

int MainWindow::currentRowHeight() const {
    switch (m_rowSizeMode) {
    case 0:  return 25;
    case 2:  return 44;
    default: return 32;
    }
}

int MainWindow::currentIconSize() const {
    switch (m_rowSizeMode) {
    case 0:  return 16;
    case 2:  return 24;
    default: return 18;
    }
}

void MainWindow::setupUi() {
    QIcon icon(QStringLiteral(":/app.png"));
    if (icon.isNull()) icon = QIcon(QStringLiteral("src/app.png"));
    if (icon.isNull()) icon = QIcon(QStringLiteral("app.png"));
    if (icon.isNull()) icon = QIcon(QCoreApplication::applicationDirPath() + QStringLiteral("/app.png"));
    if (icon.isNull()) icon = QIcon(QCoreApplication::applicationDirPath() + QStringLiteral("/../Resources/app.png"));
    if (!icon.isNull()) setWindowIcon(icon);

    auto *central = new QWidget(this);
    auto *vbox = new QVBoxLayout(central);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);

    // Table
    m_table = new QTableWidget(this);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setShowGrid(false);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setWordWrap(false);
    m_table->setTextElideMode(Qt::ElideRight);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setHighlightSections(false);
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_table->setAlternatingRowColors(true);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    m_table->installEventFilter(this);

    connect(m_table, &QTableWidget::cellDoubleClicked, this, &MainWindow::onTableDoubleClicked);
    connect(m_table, &QTableWidget::customContextMenuRequested, this, &MainWindow::onContextMenu);
    connect(m_table->horizontalHeader(), &QHeaderView::sectionClicked, this, &MainWindow::onHeaderClicked);
    vbox->addWidget(m_table, 1);

    // Bottom Bar (matches Windows 36px height)
    m_bottomBar = new QWidget(this);
    m_bottomBar->setObjectName(QStringLiteral("bottomBar"));
    m_bottomBar->setFixedHeight(36);
    auto *bottomLayout = new QHBoxLayout(m_bottomBar);
    bottomLayout->setContentsMargins(14, 0, 12, 0);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(QStringLiteral("statusLabel"));
    bottomLayout->addWidget(m_statusLabel, 1);

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setObjectName(QStringLiteral("searchEdit"));
    m_searchEdit->setPlaceholderText(tr("Type to find a program"));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setFixedWidth(280);
    m_searchEdit->setFixedHeight(26);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &MainWindow::onFilterChanged);
    bottomLayout->addWidget(m_searchEdit, 0);

    vbox->addWidget(m_bottomBar, 0);
    setCentralWidget(central);

    // Menu Bar (exact same 5 menus as Windows: File | Action | View | Settings | Help)
    auto *mb = menuBar();
    mb->setNativeMenuBar(false); // Keep unified Midnight Navy menu bar inside window on macOS & Linux

    // File
    m_menuFile = mb->addMenu(tr("&File"));
    m_actionExportHtml = m_menuFile->addAction(tr("Export to &HTML..."), this, &MainWindow::onExportHtml, QKeySequence(Qt::CTRL | Qt::Key_S));
    m_actionExportCsv = m_menuFile->addAction(tr("Export to &CSV..."), this, &MainWindow::onExportCsv);
    m_actionExportTxt = m_menuFile->addAction(tr("Export to &TXT..."), this, &MainWindow::onExportTxt);
    m_menuFile->addSeparator();
    m_actionExit = m_menuFile->addAction(tr("E&xit"), this, &QWidget::close, QKeySequence::Quit);

    // Action (dynamically populated depending on Apps vs Processes mode)
    m_menuAction = mb->addMenu(tr("&Action"));
    connect(m_menuAction, &QMenu::aboutToShow, this, &MainWindow::rebuildActionMenu);

    // View
    m_menuView = mb->addMenu(tr("&View"));
    m_actionDesktop = m_menuView->addAction(tr("&Desktop Apps"), this, &MainWindow::onSwitchToDesktopApps, QKeySequence(Qt::CTRL | Qt::Key_1));
    m_actionDesktop->setCheckable(true);
    m_actionStore = m_menuView->addAction(tr("System / &Store Apps"), this, &MainWindow::onSwitchToStoreApps, QKeySequence(Qt::CTRL | Qt::Key_2));
    m_actionStore->setCheckable(true);
    m_actionProcesses = m_menuView->addAction(tr("&Processes"), this, &MainWindow::onSwitchToProcesses, QKeySequence(Qt::CTRL | Qt::Key_3));
    m_actionProcesses->setCheckable(true);
    m_menuView->addSeparator();
    m_actionRefreshView = m_menuView->addAction(tr("&Refresh"), this, &MainWindow::onRefresh, QKeySequence(Qt::CTRL | Qt::Key_R));

    // Settings
    m_menuSettings = mb->addMenu(tr("&Settings"));
    m_actionDark = m_menuSettings->addAction(tr("&Dark Mode"), this, [this]() {
        applyDarkTheme();
        saveSettings();
    });
    m_actionDark->setCheckable(true);
    m_actionLight = m_menuSettings->addAction(tr("&Light Mode"), this, [this]() {
        applyLightTheme();
        saveSettings();
    });
    m_actionLight->setCheckable(true);
    m_menuSettings->addSeparator();
    m_actionCompact = m_menuSettings->addAction(tr("&Compact Cards (Small)"), this, [this]() {
        setRowSizeMode(0);
        saveSettings();
    });
    m_actionCompact->setCheckable(true);
    m_actionNormal = m_menuSettings->addAction(tr("&Normal Cards (Medium)"), this, [this]() {
        setRowSizeMode(1);
        saveSettings();
    });
    m_actionNormal->setCheckable(true);
    m_actionLarge = m_menuSettings->addAction(tr("&Large Cards (Expanded)"), this, [this]() {
        setRowSizeMode(2);
        saveSettings();
    });
    m_actionLarge->setCheckable(true);
    m_menuSettings->addSeparator();
    m_actionLangEn = m_menuSettings->addAction(QStringLiteral("English"), this, [this]() {
        setLanguage(AppLanguage::English);
    });
    m_actionLangEn->setCheckable(true);
    m_actionLangAr = m_menuSettings->addAction(QString::fromUtf8("العربية"), this, [this]() {
        setLanguage(AppLanguage::Arabic);
    });
    m_actionLangAr->setCheckable(true);
    m_actionLangFr = m_menuSettings->addAction(QString::fromUtf8("Français"), this, [this]() {
        setLanguage(AppLanguage::French);
    });
    m_actionLangFr->setCheckable(true);

    // Help
    m_menuHelp = mb->addMenu(tr("&Help"));
    m_actionCheckUpdates = m_menuHelp->addAction(tr("&Check for Updates..."), this, &MainWindow::onCheckUpdates);
    m_menuHelp->addSeparator();
    m_actionAbout = m_menuHelp->addAction(tr("&About Zero..."), this, &MainWindow::onAbout);

    // Ctrl+F focuses search bar
    auto *findShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_F), this);
    connect(findShortcut, &QShortcut::activated, this, [this]() {
        if (m_searchEdit) {
            m_searchEdit->setFocus();
            m_searchEdit->selectAll();
        }
    });
}

void MainWindow::rebuildActionMenu() {
    if (!m_menuAction) return;
    m_menuAction->clear();

    const int sel = getSelectedIndex();
    if (m_currentMode == ViewMode::Processes) {
        bool hasProc = (sel >= 0 && sel < static_cast<int>(m_procs.size()));
        bool hasPath = hasProc && !m_procs[sel].fullPath.empty();

        QAction *actEnd = m_menuAction->addAction(tr("&End Task\tDel"), this, &MainWindow::onEndTask);
        actEnd->setEnabled(hasProc);
        m_menuAction->addSeparator();
        QAction *actOpen = m_menuAction->addAction(tr("&Open File Location"), this, &MainWindow::onOpenProcessLocation);
        actOpen->setEnabled(hasPath);
        QAction *actProps = m_menuAction->addAction(tr("&Properties"), this, &MainWindow::onShowProcessProperties);
        actProps->setEnabled(hasPath);
        QAction *actSearch = m_menuAction->addAction(tr("&Search Online"), this, &MainWindow::onSearchProcessOnline);
        actSearch->setEnabled(hasProc);
        m_menuAction->addSeparator();
        m_menuAction->addAction(tr("&Refresh\tCtrl+R"), this, &MainWindow::onRefresh);
    } else {
        bool hasApp = (sel >= 0 && sel < static_cast<int>(m_apps.size()));
        bool hasFolder = hasApp && !openFolderPathForApp(m_apps[sel]).isEmpty();

        QAction *actUninstall = m_menuAction->addAction(tr("&Uninstall...\tEnter"), this, &MainWindow::onUninstallSelected);
        actUninstall->setEnabled(hasApp);
        QAction *actForce = m_menuAction->addAction(tr("&Force Removal...\tDel"), this, &MainWindow::onForceRemoveSelected);
        actForce->setEnabled(hasApp);
        QAction *actLeftovers = m_menuAction->addAction(tr("Scan &Leftovers..."), this, &MainWindow::onScanLeftoversSelected);
        actLeftovers->setEnabled(hasApp);
        m_menuAction->addSeparator();
        QAction *actFolder = m_menuAction->addAction(tr("&Installation Folder"), this, &MainWindow::onOpenAppFolder);
        actFolder->setEnabled(hasFolder);
        QAction *actSearch = m_menuAction->addAction(tr("&Search Online..."), this, &MainWindow::onSearchAppOnline);
        actSearch->setEnabled(hasApp);
        m_menuAction->addSeparator();
        m_menuAction->addAction(tr("&Refresh\tCtrl+R"), this, &MainWindow::onRefresh);
    }
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event) {
    if (obj == m_table && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Delete) {
            if (m_currentMode == ViewMode::Processes) onEndTask();
            else onForceRemoveSelected();
            return true;
        }
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            if (m_currentMode == ViewMode::Processes) onOpenProcessLocation();
            else onUninstallSelected();
            return true;
        }
    }
    return QMainWindow::eventFilter(obj, event);
}

void MainWindow::applyDarkTheme() {
    m_isDarkMode = true;
    if (m_actionDark) m_actionDark->setChecked(true);
    if (m_actionLight) m_actionLight->setChecked(false);

    // Deep Midnight Navy palette matching Windows src/main.cpp
    qApp->setStyle(QStringLiteral("Fusion"));
    QPalette p;
    p.setColor(QPalette::Window, QColor(26, 33, 45));          // #1A212D
    p.setColor(QPalette::WindowText, QColor(226, 232, 240));   // #E2E8F0
    p.setColor(QPalette::Base, QColor(20, 26, 36));            // #141A24
    p.setColor(QPalette::AlternateBase, QColor(28, 36, 51));   // #1C2433
    p.setColor(QPalette::Text, QColor(226, 232, 240));         // #E2E8F0
    p.setColor(QPalette::Button, QColor(34, 44, 61));          // #222C3D
    p.setColor(QPalette::ButtonText, QColor(226, 232, 240));   // #E2E8F0
    p.setColor(QPalette::Highlight, QColor(0, 120, 215));      // #0078D7
    p.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
    qApp->setPalette(p);

    setStyleSheet(QStringLiteral(
        "QMainWindow { background: #141A24; }"
        "QMenuBar { background: #1A212D; color: #E2E8F0; border-bottom: 1px solid #283548; padding: 2px 4px; font-size: 13px; }"
        "QMenuBar::item { background: transparent; padding: 4px 10px; border-radius: 4px; }"
        "QMenuBar::item:selected { background: #222C3D; border: 1px solid #0078D7; color: #FFFFFF; }"
        "QMenu { background: #1A212D; color: #E2E8F0; border: 1px solid #283548; padding: 4px; }"
        "QMenu::item { padding: 6px 24px 6px 12px; border-radius: 4px; }"
        "QMenu::item:selected { background: #0078D7; color: #FFFFFF; }"
        "QMenu::item:disabled { color: #5A697D; }"
        "QMenu::separator { height: 1px; background: #283548; margin: 4px 8px; }"
        "QWidget#bottomBar { background: #1A212D; border-top: 1px solid #283548; }"
        "QLabel#statusLabel { color: #8D9BB0; font-size: 13px; }"
        "QLineEdit#searchEdit { background: #222C3D; color: #E2E8F0; border: 1px solid #283548; border-radius: 13px; padding: 0 12px; font-size: 13px; }"
        "QLineEdit#searchEdit:focus { border: 1px solid #0078D7; }"
        "QTableWidget { background: #141A24; alternate-background-color: #1C2433; color: #E2E8F0; border: none; selection-background-color: #0078D7; selection-color: #FFFFFF; font-size: 13px; outline: 0; }"
        "QTableWidget::item { padding: 0 8px; border: none; }"
        "QTableWidget::item:selected { background: #0078D7; color: #FFFFFF; }"
        "QHeaderView { background: #1A212D; border: none; }"
        "QHeaderView::section { background: #1A212D; color: #CBD5E1; border: none; border-bottom: 1px solid #283548; border-right: 1px solid #283548; padding: 6px 12px; font-weight: 600; font-size: 12px; }"
        "QScrollBar:vertical { background: #141A24; width: 10px; margin: 0; }"
        "QScrollBar::handle:vertical { background: #2F3E56; min-height: 28px; border-radius: 5px; }"
        "QScrollBar::handle:vertical:hover { background: #415575; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
    ));
}

void MainWindow::applyLightTheme() {
    m_isDarkMode = false;
    if (m_actionDark) m_actionDark->setChecked(false);
    if (m_actionLight) m_actionLight->setChecked(true);

    qApp->setStyle(QStringLiteral("Fusion"));
    QPalette p;
    p.setColor(QPalette::Window, QColor(242, 244, 247));         // #F2F4F7
    p.setColor(QPalette::WindowText, QColor(32, 32, 32));        // #202020
    p.setColor(QPalette::Base, QColor(255, 255, 255));           // #FFFFFF
    p.setColor(QPalette::AlternateBase, QColor(246, 248, 250));  // #F6F8FA
    p.setColor(QPalette::Text, QColor(32, 32, 32));
    p.setColor(QPalette::Button, QColor(242, 244, 247));
    p.setColor(QPalette::ButtonText, QColor(32, 32, 32));
    p.setColor(QPalette::Highlight, QColor(0, 120, 215));        // #0078D7
    p.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
    qApp->setPalette(p);

    setStyleSheet(QStringLiteral(
        "QMainWindow { background: #FFFFFF; }"
        "QMenuBar { background: #F2F4F7; color: #202020; border-bottom: 1px solid #DADDE2; padding: 2px 4px; font-size: 13px; }"
        "QMenuBar::item { background: transparent; padding: 4px 10px; border-radius: 4px; }"
        "QMenuBar::item:selected { background: #E4E8F0; border: 1px solid #0078D7; color: #202020; }"
        "QMenu { background: #FFFFFF; color: #202020; border: 1px solid #DADDE2; padding: 4px; }"
        "QMenu::item { padding: 6px 24px 6px 12px; border-radius: 4px; }"
        "QMenu::item:selected { background: #0078D7; color: #FFFFFF; }"
        "QMenu::item:disabled { color: #A0A0A0; }"
        "QMenu::separator { height: 1px; background: #E1E4E8; margin: 4px 8px; }"
        "QWidget#bottomBar { background: #F2F4F7; border-top: 1px solid #DADDE2; }"
        "QLabel#statusLabel { color: #737373; font-size: 13px; }"
        "QLineEdit#searchEdit { background: #FFFFFF; color: #202020; border: 1px solid #DADDE2; border-radius: 13px; padding: 0 12px; font-size: 13px; }"
        "QLineEdit#searchEdit:focus { border: 1px solid #0078D7; }"
        "QTableWidget { background: #FFFFFF; alternate-background-color: #F6F8FA; color: #202020; border: none; selection-background-color: #0078D7; selection-color: #FFFFFF; font-size: 13px; outline: 0; }"
        "QTableWidget::item { padding: 0 8px; border: none; }"
        "QTableWidget::item:selected { background: #0078D7; color: #FFFFFF; }"
        "QHeaderView { background: #F2F4F7; border: none; }"
        "QHeaderView::section { background: #F2F4F7; color: #3C3C3C; border: none; border-bottom: 1px solid #DADDE2; border-right: 1px solid #DADDE2; padding: 6px 12px; font-weight: 600; font-size: 12px; }"
    ));
}

void MainWindow::setRowSizeMode(int mode) {
    m_rowSizeMode = mode;
    if (m_actionCompact) m_actionCompact->setChecked(mode == 0);
    if (m_actionNormal) m_actionNormal->setChecked(mode == 1);
    if (m_actionLarge) m_actionLarge->setChecked(mode == 2);

    const int rowH = currentRowHeight();
    const int iconSz = currentIconSize();
    m_table->verticalHeader()->setDefaultSectionSize(rowH);
    m_table->setIconSize(QSize(iconSz, iconSz));
}

int MainWindow::getSelectedIndex() const {
    if (!m_table) return -1;
    int row = m_table->currentRow();
    if (row < 0 || m_table->isRowHidden(row)) return -1;
    QTableWidgetItem *item0 = m_table->item(row, 0);
    if (!item0) return -1;
    bool ok = false;
    int idx = item0->data(Qt::UserRole).toInt(&ok);
    return ok ? idx : row;
}

QIcon MainWindow::resolveAppIcon(const ZeroCore::AppInfo &app) const {
    const QString iconPath = QString::fromStdWString(app.iconPath);
    if (!iconPath.isEmpty()) {
        if (QFileInfo::exists(iconPath)) {
            QIcon ic(iconPath);
            if (!ic.isNull()) return ic;
        }
        QIcon themed = QIcon::fromTheme(iconPath);
        if (!themed.isNull()) return themed;
    }

    const QString loc = QString::fromStdWString(app.installLocation);
    if (!loc.isEmpty() && QFileInfo::exists(loc)) {
        static QFileIconProvider provider;
        QIcon fileIcon = provider.icon(QFileInfo(loc));
        if (!fileIcon.isNull()) return fileIcon;
    }
    return QIcon();
}

QIcon MainWindow::resolveProcessIcon(const ZeroCore::ProcessInfo &proc) const {
    const QString iconPath = QString::fromStdWString(proc.iconPath);
    if (!iconPath.isEmpty() && QFileInfo::exists(iconPath)) {
        QIcon ic(iconPath);
        if (!ic.isNull()) return ic;
    }
    const QString fullPath = QString::fromStdWString(proc.fullPath);
    if (!fullPath.isEmpty() && QFileInfo::exists(fullPath)) {
        static QFileIconProvider provider;
        QIcon fileIcon = provider.icon(QFileInfo(fullPath));
        if (!fileIcon.isNull()) return fileIcon;
    }
    return QIcon();
}

void MainWindow::onSwitchToDesktopApps() {
    m_currentMode = ViewMode::DesktopApps;
    m_timer->stop();
    if (m_actionDesktop) m_actionDesktop->setChecked(true);
    if (m_actionStore) m_actionStore->setChecked(false);
    if (m_actionProcesses) m_actionProcesses->setChecked(false);
    if (m_searchEdit) m_searchEdit->setPlaceholderText(tr("Type to find a program"));
    m_table->horizontalHeader()->setFixedHeight(36);
    loadApps(false);
}

void MainWindow::onSwitchToStoreApps() {
    m_currentMode = ViewMode::StoreApps;
    m_timer->stop();
    if (m_actionDesktop) m_actionDesktop->setChecked(false);
    if (m_actionStore) m_actionStore->setChecked(true);
    if (m_actionProcesses) m_actionProcesses->setChecked(false);
    if (m_searchEdit) m_searchEdit->setPlaceholderText(tr("Type to find a package"));
    m_table->horizontalHeader()->setFixedHeight(36);
    loadApps(true);
}

void MainWindow::onSwitchToProcesses() {
    m_currentMode = ViewMode::Processes;
    if (m_actionDesktop) m_actionDesktop->setChecked(false);
    if (m_actionStore) m_actionStore->setChecked(false);
    if (m_actionProcesses) m_actionProcesses->setChecked(true);
    if (m_searchEdit) m_searchEdit->setPlaceholderText(tr("Type to find a process"));
    m_table->horizontalHeader()->setFixedHeight(42);
    loadProcesses();
    m_timer->start(1500);
}

void MainWindow::sortApps() {
    std::sort(m_apps.begin(), m_apps.end(), [this](const ZeroCore::AppInfo &a, const ZeroCore::AppInfo &b) {
        if (m_appSortColumn == 0) {
            int cmp = _wcsicmp(a.displayName.c_str(), b.displayName.c_str());
            return m_appSortAscending ? (cmp < 0) : (cmp > 0);
        }
        if (m_appSortColumn == 1) {
            if (a.estimatedSizeBytes != b.estimatedSizeBytes) {
                if (a.estimatedSizeBytes == 0) return false;
                if (b.estimatedSizeBytes == 0) return true;
                return m_appSortAscending ? (a.estimatedSizeBytes < b.estimatedSizeBytes)
                                          : (a.estimatedSizeBytes > b.estimatedSizeBytes);
            }
            return _wcsicmp(a.displayName.c_str(), b.displayName.c_str()) < 0;
        }
        if (m_appSortColumn == 2) {
            if (a.installDateSortKey != b.installDateSortKey) {
                if (a.installDateSortKey == 0) return false;
                if (b.installDateSortKey == 0) return true;
                return m_appSortAscending ? (a.installDateSortKey < b.installDateSortKey)
                                          : (a.installDateSortKey > b.installDateSortKey);
            }
            return _wcsicmp(a.displayName.c_str(), b.displayName.c_str()) < 0;
        }
        return false;
    });
}

void MainWindow::sortProcesses() {
    std::sort(m_procs.begin(), m_procs.end(), [this](const ZeroCore::ProcessInfo &a, const ZeroCore::ProcessInfo &b) {
        auto tieBreak = [&]() {
            if (a.memoryBytes != b.memoryBytes) return a.memoryBytes > b.memoryBytes;
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        };
        if (m_procSortColumn == 0) {
            int cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
            if (cmp != 0) return m_procSortAscending ? (cmp < 0) : (cmp > 0);
            return a.memoryBytes > b.memoryBytes;
        }
        if (m_procSortColumn == 1) {
            long long aCpu = std::llround(a.cpuPercent * 100.0);
            long long bCpu = std::llround(b.cpuPercent * 100.0);
            if (aCpu != bCpu) return m_procSortAscending ? (aCpu < bCpu) : (aCpu > bCpu);
            return tieBreak();
        }
        if (m_procSortColumn == 2) {
            if (a.memoryBytes != b.memoryBytes) {
                return m_procSortAscending ? (a.memoryBytes < b.memoryBytes) : (a.memoryBytes > b.memoryBytes);
            }
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        }
        if (m_procSortColumn == 3) {
            long long aDisk = std::llround(a.diskBytesPerSec);
            long long bDisk = std::llround(b.diskBytesPerSec);
            if (aDisk != bDisk) return m_procSortAscending ? (aDisk < bDisk) : (aDisk > bDisk);
            return tieBreak();
        }
        if (m_procSortColumn == 4) {
            long long aNet = std::llround(a.netBytesPerSec);
            long long bNet = std::llround(b.netBytesPerSec);
            if (aNet != bNet) return m_procSortAscending ? (aNet < bNet) : (aNet > bNet);
            return tieBreak();
        }
        return false;
    });
}

void MainWindow::updateProcessHeaders() {
    if (m_currentMode != ViewMode::Processes) return;
    auto arrow = [&](int col) -> QString {
        if (m_procSortColumn != col) return QString();
        return m_procSortAscending ? QStringLiteral("  \u25B4") : QStringLiteral("  \u25BE");
    };
    const QString cpuPct = QString::fromStdWString(ZeroCore::IProcessEngine::FormatPercent(m_sysStats.totalCpuPercent));
    const QString memPct = QString::fromStdWString(ZeroCore::IProcessEngine::FormatPercent(m_sysStats.totalMemoryPercent));
    const QString diskPct = QString::fromStdWString(ZeroCore::IProcessEngine::FormatPercent(m_sysStats.totalDiskPercent));
    const QString netPct = QString::fromStdWString(ZeroCore::IProcessEngine::FormatPercent(m_sysStats.totalNetPercent));

    const QStringList labels = {
        tr("Name") + arrow(0),
        cpuPct + QStringLiteral("\n") + tr("CPU") + arrow(1),
        memPct + QStringLiteral("\n") + tr("Memory") + arrow(2),
        diskPct + QStringLiteral("\n") + tr("Disk") + arrow(3),
        netPct + QStringLiteral("\n") + tr("Network") + arrow(4)
    };
    bool changed = false;
    for (int i = 0; i < labels.size(); ++i) {
        QTableWidgetItem *hdr = m_table->horizontalHeaderItem(i);
        if (!hdr || hdr->text() != labels[i]) {
            changed = true;
            break;
        }
    }
    if (changed) {
        m_table->setHorizontalHeaderLabels(labels);
    }
}

void MainWindow::onHeaderClicked(int logicalIndex) {
    if (m_currentMode == ViewMode::Processes) {
        if (m_procSortColumn == logicalIndex) {
            m_procSortAscending = !m_procSortAscending;
        } else {
            m_procSortColumn = logicalIndex;
            m_procSortAscending = (logicalIndex == 0);
        }
        sortProcesses();
        loadProcesses();
        return;
    }

    if (logicalIndex == 0) {
        if (m_appSortColumn == 0) m_appSortAscending = !m_appSortAscending;
        else {
            m_appSortColumn = 0;
            m_appSortAscending = true;
        }
        sortApps();
        loadApps(m_currentMode == ViewMode::StoreApps);
        return;
    }

    if (logicalIndex == 1 || logicalIndex == 2) {
        QMenu menu(this);
        QAction *actDesc = menu.addAction(logicalIndex == 1 ? tr("Sort Largest to Smallest") : tr("Sort Newest to Oldest"));
        QAction *actAsc = menu.addAction(logicalIndex == 1 ? tr("Sort Smallest to Largest") : tr("Sort Oldest to Newest"));
        actDesc->setCheckable(true);
        actAsc->setCheckable(true);
        if (m_appSortColumn == logicalIndex) {
            if (!m_appSortAscending) actDesc->setChecked(true);
            else actAsc->setChecked(true);
        }
        QAction *chosen = menu.exec(QCursor::pos());
        if (chosen == actDesc) {
            m_appSortColumn = logicalIndex;
            m_appSortAscending = false;
            sortApps();
            loadApps(m_currentMode == ViewMode::StoreApps);
        } else if (chosen == actAsc) {
            m_appSortColumn = logicalIndex;
            m_appSortAscending = true;
            sortApps();
            loadApps(m_currentMode == ViewMode::StoreApps);
        }
    }
}

void MainWindow::loadApps(bool store) {
    if (!m_scanner) return;
    m_apps = store ? m_scanner->EnumerateStorePackages() : m_scanner->EnumerateDesktopApps();
    sortApps();

    auto arrow = [&](int col) -> QString {
        if (m_appSortColumn != col) return QString();
        return m_appSortAscending ? QStringLiteral("  \u25B4") : QStringLiteral("  \u25BE");
    };

    m_table->setUpdatesEnabled(false);
    m_table->clear();
    m_table->setColumnCount(3);
    m_table->setHorizontalHeaderLabels({
        tr("Program Name") + arrow(0),
        tr("Size") + arrow(1),
        (store ? tr("Version") : tr("Version / Date")) + arrow(2)
    });
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_table->setColumnWidth(1, 130);
    m_table->setColumnWidth(2, 160);

    m_table->setRowCount(static_cast<int>(m_apps.size()));
    for (size_t i = 0; i < m_apps.size(); ++i) {
        const auto &app = m_apps[i];
        auto *item0 = new QTableWidgetItem(resolveAppIcon(app), QString::fromStdWString(app.displayName));
        item0->setData(Qt::UserRole, static_cast<int>(i));

        auto *item1 = new QTableWidgetItem(QString::fromStdWString(app.sizeFormatted.empty() ? L"-" : app.sizeFormatted));
        item1->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        auto *item2 = new QTableWidgetItem(QString::fromStdWString(app.version.empty() ? app.installDate : app.version));
        item2->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        m_table->setItem(static_cast<int>(i), 0, item0);
        m_table->setItem(static_cast<int>(i), 1, item1);
        m_table->setItem(static_cast<int>(i), 2, item2);
    }

    onFilterChanged(m_searchEdit ? m_searchEdit->text() : QString());
    m_table->setUpdatesEnabled(true);
    updateStatusBarText();
}

void MainWindow::loadProcesses() {
    if (!m_procEngine) return;
    m_procEngine->UpdateSnapshot();
    m_procs = m_procEngine->GetProcesses();
    m_sysStats = m_procEngine->GetSystemStats();
    sortProcesses();

    m_table->setUpdatesEnabled(false);
    m_table->clear();
    m_table->setColumnCount(5);
    updateProcessHeaders();
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c <= 4; ++c) {
        m_table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::Interactive);
    }
    m_table->setColumnWidth(1, 95);
    m_table->setColumnWidth(2, 130);
    m_table->setColumnWidth(3, 110);
    m_table->setColumnWidth(4, 110);

    m_table->setRowCount(static_cast<int>(m_procs.size()));
    for (size_t i = 0; i < m_procs.size(); ++i) {
        const auto &proc = m_procs[i];
        QString name = QString::fromStdWString(proc.name);
        if (proc.instanceCount > 1) name += QStringLiteral(" (%1)").arg(proc.instanceCount);

        auto *item0 = new QTableWidgetItem(resolveProcessIcon(proc), name);
        item0->setData(Qt::UserRole, static_cast<int>(i));

        auto *item1 = new QTableWidgetItem(QString::fromStdWString(proc.cpuText));
        auto *item2 = new QTableWidgetItem(QString::fromStdWString(proc.memoryText));
        auto *item3 = new QTableWidgetItem(QString::fromStdWString(proc.diskText));
        auto *item4 = new QTableWidgetItem(QString::fromStdWString(proc.networkText));
        item1->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        item2->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        item3->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        item4->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        m_table->setItem(static_cast<int>(i), 0, item0);
        m_table->setItem(static_cast<int>(i), 1, item1);
        m_table->setItem(static_cast<int>(i), 2, item2);
        m_table->setItem(static_cast<int>(i), 3, item3);
        m_table->setItem(static_cast<int>(i), 4, item4);
    }

    onFilterChanged(m_searchEdit ? m_searchEdit->text() : QString());
    m_table->setUpdatesEnabled(true);
    updateStatusBarText();
}

void MainWindow::onUpdateProcesses() {
    if (m_currentMode != ViewMode::Processes || !m_procEngine) return;

    QString selectedName;
    int prevIdx = getSelectedIndex();
    if (prevIdx >= 0 && prevIdx < static_cast<int>(m_procs.size())) {
        selectedName = QString::fromStdWString(m_procs[prevIdx].name);
    }

    m_procEngine->UpdateSnapshot();
    m_procs = m_procEngine->GetProcesses();
    m_sysStats = m_procEngine->GetSystemStats();
    sortProcesses();

    m_table->setUpdatesEnabled(false);

    const int currentRows = m_table->rowCount();
    const int newRows = static_cast<int>(m_procs.size());
    if (newRows != currentRows) {
        m_table->setRowCount(newRows);
    }

    int newSelectedRow = -1;
    for (int i = 0; i < newRows; ++i) {
        const auto &proc = m_procs[i];
        QString rawName = QString::fromStdWString(proc.name);
        QString displayName = rawName;
        if (proc.instanceCount > 1) displayName += QStringLiteral(" (%1)").arg(proc.instanceCount);

        auto updateCell = [&](int col, const QString &text, Qt::Alignment align) {
            QTableWidgetItem *it = m_table->item(i, col);
            if (!it) {
                it = new QTableWidgetItem(text);
                it->setTextAlignment(align);
                m_table->setItem(i, col, it);
            } else if (it->text() != text) {
                it->setText(text);
            }
            return it;
        };

        bool nameChanged = false;
        QTableWidgetItem *existing0 = m_table->item(i, 0);
        if (!existing0 || existing0->text() != displayName) {
            nameChanged = true;
        }
        QTableWidgetItem *it0 = updateCell(0, displayName, Qt::AlignLeft | Qt::AlignVCenter);
        it0->setData(Qt::UserRole, i);
        if (i >= currentRows || nameChanged) {
            it0->setIcon(resolveProcessIcon(proc));
        }
        updateCell(1, QString::fromStdWString(proc.cpuText), Qt::AlignRight | Qt::AlignVCenter);
        updateCell(2, QString::fromStdWString(proc.memoryText), Qt::AlignRight | Qt::AlignVCenter);
        updateCell(3, QString::fromStdWString(proc.diskText), Qt::AlignRight | Qt::AlignVCenter);
        updateCell(4, QString::fromStdWString(proc.networkText), Qt::AlignRight | Qt::AlignVCenter);

        if (!selectedName.isEmpty() && rawName == selectedName) {
            newSelectedRow = i;
        }
    }

    if (newSelectedRow >= 0 && newSelectedRow != m_table->currentRow()) {
        m_table->selectRow(newSelectedRow);
    }

    updateProcessHeaders();
    onFilterChanged(m_searchEdit ? m_searchEdit->text() : QString());
    m_table->setUpdatesEnabled(true);
    updateStatusBarText();
}

void MainWindow::onFilterChanged(const QString &text) {
    QString query = text.trimmed().toLower();
    for (int r = 0; r < m_table->rowCount(); ++r) {
        bool match = query.isEmpty();
        if (!match) {
            QTableWidgetItem *item = m_table->item(r, 0);
            if (item && item->text().toLower().contains(query)) match = true;
        }
        m_table->setRowHidden(r, !match);
    }
    updateStatusBarText();
}

void MainWindow::updateStatusBarText() {
    int visibleCount = 0;
    uint64_t totalBytes = 0;
    for (int r = 0; r < m_table->rowCount(); ++r) {
        if (m_table->isRowHidden(r)) continue;
        visibleCount++;
        if (m_currentMode != ViewMode::Processes) {
            QTableWidgetItem *item0 = m_table->item(r, 0);
            if (item0) {
                int idx = item0->data(Qt::UserRole).toInt();
                if (idx >= 0 && idx < static_cast<int>(m_apps.size())) {
                    totalBytes += m_apps[idx].estimatedSizeBytes;
                }
            }
        }
    }

    if (m_currentMode == ViewMode::Processes) {
        m_statusLabel->setText(tr("%1 processes (CPU: %2, Memory: %3 / %4)")
            .arg(visibleCount)
            .arg(QString::fromStdWString(ZeroCore::IProcessEngine::FormatPercent(m_sysStats.totalCpuPercent)))
            .arg(QString::fromStdWString(ZeroCore::IProcessEngine::FormatMemory(m_sysStats.usedPhysMemBytes)))
            .arg(QString::fromStdWString(ZeroCore::IProcessEngine::FormatMemory(m_sysStats.totalPhysMemBytes))));
    } else if (totalBytes > 0) {
        m_statusLabel->setText(tr("%1 programs of %2 size in total")
            .arg(visibleCount)
            .arg(formatBytes(totalBytes)));
    } else {
        m_statusLabel->setText(tr("%1 programs").arg(visibleCount));
    }
}

void MainWindow::onRefresh() {
    if (m_currentMode == ViewMode::Processes) loadProcesses();
    else loadApps(m_currentMode == ViewMode::StoreApps);
}

void MainWindow::showLeftoversDialog(const ZeroCore::AppInfo &app) {
    if (!m_cleaner) return;

    std::vector<ZeroCore::LeftoverItem> items = m_cleaner->ScanLeftovers(app);
    if (items.empty()) {
        QMessageBox::information(this, tr("Leftover Scan"),
            tr("No leftover files or configuration entries were found for %1.")
                .arg(QString::fromStdWString(app.displayName)));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Leftover Files Found - %1").arg(QString::fromStdWString(app.displayName)));
    dlg.resize(780, 460);

    auto *layout = new QVBoxLayout(&dlg);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(10);

    auto *infoLbl = new QLabel(
        tr("Zero found %1 leftover item(s) for %2. Review and select items to remove:")
            .arg(items.size())
            .arg(QString::fromStdWString(app.displayName)),
        &dlg);
    infoLbl->setWordWrap(true);
    layout->addWidget(infoLbl);

    auto *list = new QTableWidget(&dlg);
    list->setColumnCount(3);
    list->setHorizontalHeaderLabels({ tr("Type"), tr("Path"), tr("Size") });
    list->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    list->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    list->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    list->verticalHeader()->setVisible(false);
    list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setAlternatingRowColors(true);
    list->setRowCount(static_cast<int>(items.size()));

    for (size_t i = 0; i < items.size(); ++i) {
        const auto &it = items[i];
        auto *c0 = new QTableWidgetItem(formatLeftoverType(it.type));
        c0->setCheckState(it.selected ? Qt::Checked : Qt::Unchecked);
        auto *c1 = new QTableWidgetItem(QString::fromStdWString(it.path));
        auto *c2 = new QTableWidgetItem(formatBytes(it.sizeBytes));
        c2->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        list->setItem(static_cast<int>(i), 0, c0);
        list->setItem(static_cast<int>(i), 1, c1);
        list->setItem(static_cast<int>(i), 2, c2);
    }
    layout->addWidget(list, 1);

    auto *btnRow = new QHBoxLayout();
    auto *btnAll = new QPushButton(tr("Select All"), &dlg);
    auto *btnNone = new QPushButton(tr("Deselect All"), &dlg);
    auto *btnDelete = new QPushButton(tr("Delete Selected"), &dlg);
    auto *btnClose = new QPushButton(tr("Close"), &dlg);
    btnDelete->setStyleSheet(QStringLiteral("QPushButton { background: #0078D7; color: #FFFFFF; border: none; border-radius: 4px; padding: 6px 16px; font-weight: 600; } QPushButton:hover { background: #188CEB; }"));

    btnRow->addWidget(btnAll);
    btnRow->addWidget(btnNone);
    btnRow->addStretch(1);
    btnRow->addWidget(btnDelete);
    btnRow->addWidget(btnClose);
    layout->addLayout(btnRow);

    connect(btnAll, &QPushButton::clicked, &dlg, [list]() {
        for (int r = 0; r < list->rowCount(); ++r) {
            if (auto *c = list->item(r, 0)) c->setCheckState(Qt::Checked);
        }
    });
    connect(btnNone, &QPushButton::clicked, &dlg, [list]() {
        for (int r = 0; r < list->rowCount(); ++r) {
            if (auto *c = list->item(r, 0)) c->setCheckState(Qt::Unchecked);
        }
    });
    connect(btnClose, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnDelete, &QPushButton::clicked, &dlg, [&]() {
        int checkedCount = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            auto *c = list->item(static_cast<int>(i), 0);
            items[i].selected = (c && c->checkState() == Qt::Checked);
            if (items[i].selected) checkedCount++;
        }
        if (checkedCount == 0) {
            QMessageBox::information(&dlg, tr("Leftover Cleaner"), tr("Please select at least one item to delete."));
            return;
        }
        if (QMessageBox::warning(&dlg, tr("Confirm Removal"),
                tr("Permanently remove the %1 selected leftover item(s)?").arg(checkedCount),
                QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        std::string err;
        if (m_cleaner->CleanItems(items, err)) {
            QMessageBox::information(&dlg, tr("Success"), tr("All selected leftover items have been removed."));
            dlg.accept();
        } else {
            QMessageBox::warning(&dlg, tr("Partial Cleanup"),
                tr("Some items could not be removed:\n%1").arg(QString::fromStdString(err)));
            dlg.accept();
        }
    });

    dlg.exec();
}

void MainWindow::onUninstallSelected() {
    if (m_currentMode == ViewMode::Processes || !m_scanner) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_apps.size())) return;
    const auto app = m_apps[idx];

    if (QMessageBox::question(this, tr("Uninstall"),
            tr("Run uninstaller for %1?").arg(QString::fromStdWString(app.displayName))) != QMessageBox::Yes) {
        return;
    }

    std::string err;
    if (!m_scanner->LaunchUninstall(app, err)) {
        QMessageBox::warning(this, tr("Uninstall Failed"),
            err.empty() ? tr("Failed to uninstall %1.").arg(QString::fromStdWString(app.displayName))
                        : QString::fromStdString(err));
        return;
    }

    showLeftoversDialog(app);
    onRefresh();
}

void MainWindow::onForceRemoveSelected() {
    if (m_currentMode == ViewMode::Processes || !m_scanner) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_apps.size())) return;
    const auto app = m_apps[idx];

    if (QMessageBox::warning(this, tr("Force Removal"),
            tr("Force remove %1 and scan for leftover files?").arg(QString::fromStdWString(app.displayName)),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    std::string err;
    m_scanner->ForceRemove(app, err);
    showLeftoversDialog(app);
    if (!err.empty()) {
        QMessageBox::warning(this, tr("Force Removal Notice"), QString::fromStdString(err));
    }
    onRefresh();
}

void MainWindow::onScanLeftoversSelected() {
    if (m_currentMode == ViewMode::Processes) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_apps.size())) return;
    showLeftoversDialog(m_apps[idx]);
}

void MainWindow::onOpenAppFolder() {
    if (m_currentMode == ViewMode::Processes) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_apps.size())) return;
    QString folder = openFolderPathForApp(m_apps[idx]);
    if (!folder.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
    }
}

void MainWindow::onSearchAppOnline() {
    if (m_currentMode == ViewMode::Processes) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_apps.size())) return;
    QUrl url(QStringLiteral("https://www.google.com/search"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), QString::fromStdWString(m_apps[idx].displayName));
    url.setQuery(q);
    QDesktopServices::openUrl(url);
}

void MainWindow::onEndTask() {
    if (m_currentMode != ViewMode::Processes || !m_procEngine) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_procs.size())) return;
    const auto &proc = m_procs[idx];

    QString msg = tr("Are you sure you want to end process '%1'").arg(QString::fromStdWString(proc.name));
    if (proc.instanceCount > 1) msg += tr(" (%1 instances)").arg(proc.instanceCount);
    msg += QStringLiteral("?");

    if (QMessageBox::warning(this, tr("End Task - Zero"), msg, QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
        m_procEngine->TerminateProcessGroup(proc);
        loadProcesses();
    }
}

void MainWindow::onOpenProcessLocation() {
    if (m_currentMode != ViewMode::Processes) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_procs.size())) return;
    QString path = QString::fromStdWString(m_procs[idx].fullPath);
    if (!path.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
    }
}

void MainWindow::onShowProcessProperties() {
    if (m_currentMode != ViewMode::Processes) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_procs.size())) return;
    const auto &proc = m_procs[idx];
    QString path = QString::fromStdWString(proc.fullPath);
    QFileInfo fi(path);

    QString details = tr("Name: %1\nPID: %2\nInstances: %3\nCPU: %4\nMemory: %5\nDisk: %6\nNetwork: %7")
        .arg(QString::fromStdWString(proc.name))
        .arg(proc.pid)
        .arg(proc.instanceCount)
        .arg(QString::fromStdWString(proc.cpuText))
        .arg(QString::fromStdWString(proc.memoryText))
        .arg(QString::fromStdWString(proc.diskText))
        .arg(QString::fromStdWString(proc.networkText));
    if (!path.isEmpty()) {
        details += tr("\nPath: %1").arg(path);
        if (fi.exists()) {
            details += tr("\nFile Size: %1\nModified: %2")
                .arg(formatBytes(static_cast<uint64_t>(fi.size())))
                .arg(fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
        }
    }
    QMessageBox::information(this, tr("Process Properties"), details);
}

void MainWindow::onSearchProcessOnline() {
    if (m_currentMode != ViewMode::Processes) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_procs.size())) return;
    QUrl url(QStringLiteral("https://www.google.com/search"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), QString::fromStdWString(m_procs[idx].name) + QStringLiteral(" process"));
    url.setQuery(q);
    QDesktopServices::openUrl(url);
}

void MainWindow::onExportHtml() {
    QString defaultName = (m_currentMode == ViewMode::Processes)
        ? QStringLiteral("Zero_Processes.html")
        : QStringLiteral("Zero_Programs.html");
    QString path = QFileDialog::getSaveFileName(this, tr("Export to HTML"), defaultName, tr("HTML Files (*.html)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Export Failed"), tr("Unable to write file:\n%1").arg(path));
        return;
    }

    QString html;
    const QString title = (m_currentMode == ViewMode::Processes) ? tr("Running Processes") : tr("Installed Programs");
    const size_t count = (m_currentMode == ViewMode::Processes) ? m_procs.size() : m_apps.size();
    html += QStringLiteral("<!DOCTYPE html><html lang='en'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>Zero - %1</title>").arg(title);
    html += QStringLiteral("<style>body{font-family:'Segoe UI',system-ui,sans-serif;background:#141A24;color:#E2E8F0;margin:0;padding:28px;}");
    html += QStringLiteral(".card{background:#1A212D;border:1px solid #283548;border-top:3px solid #0078D7;border-radius:8px;overflow:hidden;}");
    html += QStringLiteral(".header{padding:18px 22px;background:#1A212D;border-bottom:1px solid #283548;display:flex;justify-content:space-between;align-items:center;}");
    html += QStringLiteral(".header h1{margin:0;font-size:20px;color:#E2E8F0;font-weight:600;}.header span{color:#8D9BB0;font-size:13px;}");
    html += QStringLiteral("table{width:100%;border-collapse:collapse;}th,td{padding:10px 16px;border-bottom:1px solid #283548;text-align:left;font-size:13px;}");
    html += QStringLiteral("th{background:#1A212D;color:#CBD5E1;font-weight:600;border-bottom:2px solid #283548;}");
    html += QStringLiteral("tbody tr:nth-child(odd){background:#141A24;}tbody tr:nth-child(even){background:#1C2433;}tbody tr:hover{background:#0078D7;color:#FFFFFF;}");
    html += QStringLiteral("tbody tr:last-child td{border-bottom:none;}.num{text-align:right;white-space:nowrap;}</style></head><body>");
    html += QStringLiteral("<div class='card'><div class='header'><h1>Zero — %1</h1><span>%2 items</span></div><table><thead><tr>").arg(title).arg(count);

    if (m_currentMode == ViewMode::Processes) {
        html += QStringLiteral("<th>Name</th><th class='num'>CPU</th><th class='num'>Memory</th><th class='num'>Disk</th><th class='num'>Network</th></tr></thead><tbody>");
        for (const auto &p : m_procs) {
            html += QStringLiteral("<tr><td>%1</td><td class='num'>%2</td><td class='num'>%3</td><td class='num'>%4</td><td class='num'>%5</td></tr>")
                .arg(QString::fromStdWString(p.name).toHtmlEscaped(),
                     QString::fromStdWString(p.cpuText).toHtmlEscaped(),
                     QString::fromStdWString(p.memoryText).toHtmlEscaped(),
                     QString::fromStdWString(p.diskText).toHtmlEscaped(),
                     QString::fromStdWString(p.networkText).toHtmlEscaped());
        }
    } else {
        html += QStringLiteral("<th>Program Name</th><th class='num'>Size</th><th>Version / Date</th></tr></thead><tbody>");
        for (const auto &a : m_apps) {
            html += QStringLiteral("<tr><td>%1</td><td class='num'>%2</td><td>%3</td></tr>")
                .arg(QString::fromStdWString(a.displayName).toHtmlEscaped(),
                     QString::fromStdWString(a.sizeFormatted.empty() ? L"-" : a.sizeFormatted).toHtmlEscaped(),
                     QString::fromStdWString(a.version.empty() ? a.installDate : a.version).toHtmlEscaped());
        }
    }
    html += QStringLiteral("</tbody></table></div></body></html>");
    file.write(html.toUtf8());
    file.close();
    QMessageBox::information(this, tr("Export Complete"), tr("Saved HTML report to:\n%1").arg(path));
}

void MainWindow::onExportCsv() {
    QString defaultName = (m_currentMode == ViewMode::Processes)
        ? QStringLiteral("Zero_Processes.csv")
        : QStringLiteral("Zero_Programs.csv");
    QString path = QFileDialog::getSaveFileName(this, tr("Export to CSV"), defaultName, tr("CSV Files (*.csv)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Export Failed"), tr("Unable to write file:\n%1").arg(path));
        return;
    }

    QString csv;
    if (m_currentMode == ViewMode::Processes) {
        csv += QStringLiteral("Name,CPU,Memory,Disk,Network\n");
        for (const auto &p : m_procs) {
            csv += QStringLiteral("%1,%2,%3,%4,%5\n")
                .arg(formatCsvField(QString::fromStdWString(p.name)),
                     formatCsvField(QString::fromStdWString(p.cpuText)),
                     formatCsvField(QString::fromStdWString(p.memoryText)),
                     formatCsvField(QString::fromStdWString(p.diskText)),
                     formatCsvField(QString::fromStdWString(p.networkText)));
        }
    } else {
        csv += QStringLiteral("Program Name,Size,Version / Date\n");
        for (const auto &a : m_apps) {
            csv += QStringLiteral("%1,%2,%3\n")
                .arg(formatCsvField(QString::fromStdWString(a.displayName)),
                     formatCsvField(QString::fromStdWString(a.sizeFormatted.empty() ? L"-" : a.sizeFormatted)),
                     formatCsvField(QString::fromStdWString(a.version.empty() ? a.installDate : a.version)));
        }
    }
    file.write(csv.toUtf8());
    file.close();
    QMessageBox::information(this, tr("Export Complete"), tr("Saved CSV report to:\n%1").arg(path));
}

void MainWindow::onExportTxt() {
    QString defaultName = (m_currentMode == ViewMode::Processes)
        ? QStringLiteral("Zero_Processes.txt")
        : QStringLiteral("Zero_Programs.txt");
    QString path = QFileDialog::getSaveFileName(this, tr("Export to TXT"), defaultName, tr("Text Files (*.txt)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Export Failed"), tr("Unable to write file:\n%1").arg(path));
        return;
    }

    QString txt;
    if (m_currentMode == ViewMode::Processes) {
        txt += QStringLiteral("Zero - Running Processes (%1)\n").arg(m_procs.size());
        txt += QStringLiteral("============================================================\n\n");
        for (const auto &p : m_procs) {
            txt += QString::fromStdWString(p.name);
            if (p.instanceCount > 1) txt += QStringLiteral(" (%1)").arg(p.instanceCount);
            txt += QStringLiteral("\n");
            txt += QStringLiteral("  CPU: %1 | Memory: %2 | Disk: %3 | Network: %4\n")
                .arg(QString::fromStdWString(p.cpuText),
                     QString::fromStdWString(p.memoryText),
                     QString::fromStdWString(p.diskText),
                     QString::fromStdWString(p.networkText));
            if (!p.fullPath.empty()) {
                txt += QStringLiteral("  Path: %1\n").arg(QString::fromStdWString(p.fullPath));
            }
            txt += QStringLiteral("\n");
        }
    } else {
        txt += QStringLiteral("Zero - Installed Programs (%1)\n").arg(m_apps.size());
        txt += QStringLiteral("============================================================\n\n");
        for (const auto &a : m_apps) {
            txt += QString::fromStdWString(a.displayName) + QStringLiteral("\n");
            if (!a.sizeFormatted.empty()) txt += QStringLiteral("  Size: %1\n").arg(QString::fromStdWString(a.sizeFormatted));
            if (!a.version.empty())       txt += QStringLiteral("  Version: %1\n").arg(QString::fromStdWString(a.version));
            if (!a.publisher.empty())     txt += QStringLiteral("  Publisher: %1\n").arg(QString::fromStdWString(a.publisher));
            if (!a.installLocation.empty()) txt += QStringLiteral("  Location: %1\n").arg(QString::fromStdWString(a.installLocation));
            txt += QStringLiteral("\n");
        }
    }
    file.write(txt.toUtf8());
    file.close();
    QMessageBox::information(this, tr("Export Complete"), tr("Saved TXT report to:\n%1").arg(path));
}

void MainWindow::onCheckUpdates() {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QProcess proc;
    proc.start(QStringLiteral("curl"), QStringList()
        << QStringLiteral("-fsSL")
        << QStringLiteral("--max-time") << QStringLiteral("8")
        << QStringLiteral("-H") << QStringLiteral("User-Agent: Zero-Updater/0.1.1")
        << QString::fromLatin1(GITHUB_API_LATEST));

    bool ok = proc.waitForFinished(10000) && proc.exitCode() == 0;
    QApplication::restoreOverrideCursor();

    if (!ok) {
        if (QMessageBox::question(this, tr("Check for Updates"),
                tr("Unable to check GitHub automatically. Open the releases page in your browser?"),
                QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
            QDesktopServices::openUrl(QUrl(QString::fromLatin1(GITHUB_RELEASES_URL)));
        }
        return;
    }

    QJsonDocument doc = QJsonDocument::fromJson(proc.readAllStandardOutput());
    if (!doc.isObject()) {
        QMessageBox::information(this, tr("Check for Updates"), tr("No releases found yet on GitHub."));
        return;
    }

    QJsonObject obj = doc.object();
    QString tag = obj.value(QStringLiteral("tag_name")).toString();
    QString htmlUrl = obj.value(QStringLiteral("html_url")).toString();
    if (htmlUrl.isEmpty()) htmlUrl = QString::fromLatin1(GITHUB_RELEASES_URL);

    if (isRemoteNewer(parseVersion(tag), parseVersion(QString::fromLatin1(APP_VERSION_STR)))) {
        if (QMessageBox::information(this, tr("Update Available"),
                tr("A new version of Zero is available: %1 (current: %2).\nOpen the release page to download it?")
                    .arg(tag, QString::fromLatin1(APP_VERSION_STR)),
                QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
            QDesktopServices::openUrl(QUrl(htmlUrl));
        }
    } else {
        QMessageBox::information(this, tr("Up to Date"),
            tr("You are using the latest version of Zero (%1).").arg(QString::fromLatin1(APP_VERSION_STR)));
    }
}

void MainWindow::onAbout() {
    QDialog dlg(this);
    dlg.setWindowTitle(trText("About Zero", "حول Zero", "À propos de Zero"));
    dlg.setFixedSize(500, 270);

    const QString bg      = m_isDarkMode ? QStringLiteral("#141A24") : QStringLiteral("#FFFFFF");
    const QString cardBg  = m_isDarkMode ? QStringLiteral("#1A212D") : QStringLiteral("#F2F4F7");
    const QString border  = m_isDarkMode ? QStringLiteral("#283548") : QStringLiteral("#DADDE2");
    const QString txt     = m_isDarkMode ? QStringLiteral("#E2E8F0") : QStringLiteral("#202020");
    const QString muted   = m_isDarkMode ? QStringLiteral("#8D9BB0") : QStringLiteral("#737373");
    const QString secBg   = m_isDarkMode ? QStringLiteral("#222C3D") : QStringLiteral("#F2F4F7");
    const QString secTxt  = m_isDarkMode ? QStringLiteral("#FFFFFF") : QStringLiteral("#202020");

    dlg.setStyleSheet(QStringLiteral(
        "QDialog { background: %1; }"
        "QFrame#aboutCard { background: %2; border: 1px solid %3; border-radius: 8px; }"
        "QLabel#aboutTitle { color: %4; font-size: 18px; font-weight: 700; }"
        "QLabel#aboutSub { color: %5; font-size: 12px; }"
        "QLabel#aboutBody { color: %4; font-size: 13px; }"
        "QLabel#aboutMeta { color: %5; font-size: 12px; }"
        "QPushButton#btnOk { background: #0078D7; color: #FFFFFF; border: 1px solid #2896FF; border-radius: 16px; padding: 6px 24px; font-weight: 700; }"
        "QPushButton#btnOk:hover { background: #188CEB; }"
        "QPushButton#btnGh { background: %6; color: %7; border: 1px solid %3; border-radius: 16px; padding: 6px 20px; }"
        "QPushButton#btnGh:hover { border-color: #0078D7; }"
    ).arg(bg, cardBg, border, txt, muted, secBg, secTxt));

    auto *vbox = new QVBoxLayout(&dlg);
    vbox->setContentsMargins(20, 20, 20, 20);
    vbox->setSpacing(14);

    auto *hdrRow = new QHBoxLayout();
    hdrRow->setSpacing(14);
    auto *iconLbl = new QLabel(&dlg);
    const QIcon appIcon = windowIcon();
    if (!appIcon.isNull()) iconLbl->setPixmap(appIcon.pixmap(42, 42));
    hdrRow->addWidget(iconLbl, 0, Qt::AlignVCenter);

    auto *titleBox = new QVBoxLayout();
    titleBox->setSpacing(2);
    auto *titleLbl = new QLabel(QStringLiteral("Zero"), &dlg);
    titleLbl->setObjectName(QStringLiteral("aboutTitle"));
    auto *subLbl = new QLabel(
        trText("Version ", "الإصدار ", "Version ") + QString::fromLatin1(APP_VERSION_STR) +
        trText(" (Portable)", " (محمول)", " (Portable)"), &dlg);
    subLbl->setObjectName(QStringLiteral("aboutSub"));
    titleBox->addWidget(titleLbl);
    titleBox->addWidget(subLbl);
    hdrRow->addLayout(titleBox, 1);
    vbox->addLayout(hdrRow);

    auto *card = new QFrame(&dlg);
    card->setObjectName(QStringLiteral("aboutCard"));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(16, 16, 16, 16);
    cardLayout->setSpacing(10);

    auto *bodyLbl = new QLabel(trText(
        "Fast, lightweight standalone uninstaller and leftover cleaner.",
        "أداة سريعة وخفيفة لإزالة البرامج وتنظيف بقاياها ومراقبة العمليات.",
        "Désinstalleur rapide et léger avec nettoyage des résidus."), card);
    bodyLbl->setObjectName(QStringLiteral("aboutBody"));
    bodyLbl->setWordWrap(true);

    auto *metaLbl = new QLabel(trText(
        "Developer: Hamza Bellouch\nLicense: Apache License 2.0\nC++",
        "المطوّر: Hamza Bellouch\nالرخصة: Apache License 2.0\nC++",
        "Développeur : Hamza Bellouch\nLicence : Apache License 2.0\nC++"), card);
    metaLbl->setObjectName(QStringLiteral("aboutMeta"));

    cardLayout->addWidget(bodyLbl);
    cardLayout->addWidget(metaLbl);
    cardLayout->addStretch(1);
    vbox->addWidget(card, 1);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnGh = new QPushButton(QStringLiteral("GitHub"), &dlg);
    btnGh->setObjectName(QStringLiteral("btnGh"));
    {
        static const char *kSvgPath =
            "M12 .297c-6.63 0-12 5.373-12 12 0 5.303 3.438 9.8 8.205 11.385"
            ".6.113.82-.258.82-.577 0-.285-.01-1.04-.015-2.04"
            "-3.338.724-4.042-1.61-4.042-1.61C4.422 18.07 3.633 17.7 3.633 17.7"
            "c-1.087-.744.084-.729.084-.729 1.205.084 1.838 1.236 1.838 1.236"
            " 1.07 1.835 2.809 1.305 3.495.998.108-.776.417-1.305.76-1.605"
            "-2.665-.3-5.466-1.332-5.466-5.93 0-1.31.465-2.38 1.235-3.22"
            "-.135-.303-.54-1.523.105-3.176 0 0 1.005-.322 3.3 1.23"
            ".96-.267 1.98-.399 3-.405 1.02.006 2.04.138 3 .405"
            " 2.28-1.552 3.285-1.23 3.285-1.23.645 1.653.24 2.873.12 3.176"
            ".765.84 1.23 1.91 1.23 3.22 0 4.61-2.805 5.625-5.475 5.92"
            ".42.36.81 1.096.81 2.22 0 1.606-.015 2.896-.015 3.286"
            " 0 .315.21.69.825.57C20.565 22.092 24 17.592 24 12.297"
            "c0-6.627-5.373-12-12-12";
        QPainterPath path;
        path.setFillRule(Qt::WindingFill);
        const char *p = kSvgPath;
        auto skipSep = [&]() { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') ++p; };
        auto readNum = [&](qreal &out) -> bool {
            skipSep();
            const char *start = p;
            if (*p == '+' || *p == '-') ++p;
            bool hasDigit = false, hasDot = false;
            while (*p) {
                if (*p >= '0' && *p <= '9') { hasDigit = true; ++p; }
                else if (*p == '.' && !hasDot) { hasDot = true; ++p; }
                else break;
            }
            if (!hasDigit) { p = start; return false; }
            out = QByteArray(start, static_cast<int>(p - start)).toDouble();
            return true;
        };
        char cmd = 0;
        qreal cx = 0, cy = 0;
        while (*p) {
            skipSep();
            if (!*p) break;
            if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) cmd = *p++;
            if (cmd == 'M' || cmd == 'm') {
                qreal x1, y1; if (!readNum(x1) || !readNum(y1)) break;
                if (cmd == 'm') { cx += x1; cy += y1; } else { cx = x1; cy = y1; }
                path.moveTo(cx, cy);
                cmd = (cmd == 'm') ? 'l' : 'L';
            } else if (cmd == 'C' || cmd == 'c') {
                qreal x1, y1, x2, y2, x3, y3;
                if (!readNum(x1) || !readNum(y1) || !readNum(x2) || !readNum(y2) || !readNum(x3) || !readNum(y3)) break;
                qreal ox = (cmd == 'c') ? cx : 0, oy = (cmd == 'c') ? cy : 0;
                path.cubicTo(ox + x1, oy + y1, ox + x2, oy + y2, ox + x3, oy + y3);
                cx = ox + x3; cy = oy + y3;
            } else if (cmd == 'L' || cmd == 'l') {
                qreal x1, y1; if (!readNum(x1) || !readNum(y1)) break;
                cx = (cmd == 'l') ? cx + x1 : x1;
                cy = (cmd == 'l') ? cy + y1 : y1;
                path.lineTo(cx, cy);
            } else if (cmd == 'H' || cmd == 'h') {
                qreal x1; if (!readNum(x1)) break;
                cx = (cmd == 'h') ? cx + x1 : x1;
                path.lineTo(cx, cy);
            } else if (cmd == 'V' || cmd == 'v') {
                qreal y1; if (!readNum(y1)) break;
                cy = (cmd == 'v') ? cy + y1 : y1;
                path.lineTo(cx, cy);
            } else if (cmd == 'Z' || cmd == 'z') {
                path.closeSubpath();
            } else break;
        }
        path.closeSubpath();

        const qreal dpr = qApp->devicePixelRatio();
        const int px = qRound(16 * dpr);
        QPixmap ghPm(px, px);
        ghPm.setDevicePixelRatio(dpr);
        ghPm.fill(Qt::transparent);
        QPainter painter(&ghPm);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.scale(16.0 / 24.0, 16.0 / 24.0);
        painter.fillPath(path, m_isDarkMode ? QColor(255, 255, 255) : QColor(32, 32, 32));
        btnGh->setIcon(QIcon(ghPm));
        btnGh->setIconSize(QSize(16, 16));
    }
    auto *btnOk = new QPushButton(trText("OK", "موافق", "OK"), &dlg);
    btnOk->setObjectName(QStringLiteral("btnOk"));
    btnOk->setDefault(true);
    btnRow->addWidget(btnGh);
    btnRow->addWidget(btnOk);
    vbox->addLayout(btnRow);

    connect(btnGh, &QPushButton::clicked, &dlg, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/hamzabellouch/zero")));
    });
    connect(btnOk, &QPushButton::clicked, &dlg, &QDialog::accept);
    dlg.exec();
}

void MainWindow::onTableDoubleClicked(int, int) {
    if (m_currentMode == ViewMode::Processes) onOpenProcessLocation();
    else onUninstallSelected();
}

void MainWindow::onContextMenu(const QPoint &pos) {
    QMenu menu(this);
    const int sel = getSelectedIndex();

    if (m_currentMode == ViewMode::Processes) {
        bool hasProc = (sel >= 0 && sel < static_cast<int>(m_procs.size()));
        bool hasPath = hasProc && !m_procs[sel].fullPath.empty();

        QAction *actEnd = menu.addAction(tr("&End Task\tDel"), this, &MainWindow::onEndTask);
        actEnd->setEnabled(hasProc);
        menu.addSeparator();
        QAction *actOpen = menu.addAction(tr("&Open File Location"), this, &MainWindow::onOpenProcessLocation);
        actOpen->setEnabled(hasPath);
        QAction *actProps = menu.addAction(tr("&Properties"), this, &MainWindow::onShowProcessProperties);
        actProps->setEnabled(hasPath);
        QAction *actSearch = menu.addAction(tr("&Search Online"), this, &MainWindow::onSearchProcessOnline);
        actSearch->setEnabled(hasProc);
        menu.addSeparator();
        menu.addAction(tr("&Refresh\tCtrl+R"), this, &MainWindow::onRefresh);
    } else {
        bool hasApp = (sel >= 0 && sel < static_cast<int>(m_apps.size()));
        bool hasFolder = hasApp && !openFolderPathForApp(m_apps[sel]).isEmpty();

        QAction *actUninstall = menu.addAction(tr("&Uninstall...\tEnter"), this, &MainWindow::onUninstallSelected);
        actUninstall->setEnabled(hasApp);
        QAction *actForce = menu.addAction(tr("&Force Removal...\tDel"), this, &MainWindow::onForceRemoveSelected);
        actForce->setEnabled(hasApp);
        QAction *actLeftovers = menu.addAction(tr("Scan &Leftovers..."), this, &MainWindow::onScanLeftoversSelected);
        actLeftovers->setEnabled(hasApp);
        menu.addSeparator();
        QAction *actFolder = menu.addAction(tr("&Installation Folder"), this, &MainWindow::onOpenAppFolder);
        actFolder->setEnabled(hasFolder);
        QAction *actSearch = menu.addAction(tr("&Search Online..."), this, &MainWindow::onSearchAppOnline);
        actSearch->setEnabled(hasApp);
        menu.addSeparator();
        menu.addAction(tr("&Refresh\tCtrl+R"), this, &MainWindow::onRefresh);
    }

    menu.exec(m_table->viewport()->mapToGlobal(pos));
}

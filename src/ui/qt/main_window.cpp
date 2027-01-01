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
#include <QStandardPaths>
#include <QDialog>
#include <QFrame>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QProgressBar>
#include <QProcess>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QCursor>
#include <QDateTime>
#include <QShortcut>
#include <QRegularExpression>
#include <QThread>
#include <QPointer>
#include <QTextStream>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>

namespace {
    const char *APP_VERSION_STR = "0.1.3-beta";
    const char *APP_USER_AGENT = "Zero-Updater/0.1.3";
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

    QString normalizeSha256Hex(QString raw) {
        raw = raw.trimmed().toLower();
        if (raw.startsWith(QStringLiteral("sha256:"))) {
            raw = raw.mid(7).trimmed();
        }
        if (raw.size() != 64) return QString();
        for (QChar ch : raw) {
            const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            if (!hex) return QString();
        }
        return raw;
    }

    QString parseSha256FromChecksumText(const QByteArray &data, const QString &assetName) {
        const QString text = QString::fromUtf8(data);
        const QStringList lines = text.split('\n');
        QString firstValid;
        for (QString line : lines) {
            line = line.trimmed();
            if (line.size() < 64) continue;
            QString hex = normalizeSha256Hex(line.left(64));
            if (hex.isEmpty()) continue;
            if (firstValid.isEmpty()) firstValid = hex;
            if (!assetName.isEmpty() && line.size() > 64 && line.mid(64).contains(assetName, Qt::CaseInsensitive)) {
                return hex;
            }
        }
        return firstValid;
    }

    QString computeFileSha256(const QString &filePath) {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) return QString();
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!hash.addData(&f)) return QString();
        return QString::fromLatin1(hash.result().toHex()).toLower();
    }

    bool isValidElfBinary(const QString &filePath) {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) return false;
        const QByteArray magic = f.read(4);
        return magic.size() == 4 && magic[0] == '\x7f' && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F';
    }

    struct ReleaseAsset {
        QString name;
        QString downloadUrl;
        QString sha256;
    };

    ReleaseAsset selectPlatformAsset(const QList<ReleaseAsset> &assets, bool isLinuxAppImage, bool &outIsInPlaceAppImage) {
        outIsInPlaceAppImage = false;
#if defined(Q_OS_MACOS)
        for (const auto &a : assets) {
            const QString lower = a.name.toLower();
            if (lower.endsWith(QStringLiteral(".dmg")) && lower.contains(QStringLiteral("portable"))) {
                return a;
            }
        }
        for (const auto &a : assets) {
            if (a.name.toLower().endsWith(QStringLiteral(".dmg"))) return a;
        }
        for (const auto &a : assets) {
            if (a.name.toLower().endsWith(QStringLiteral(".pkg"))) return a;
        }
#elif defined(Q_OS_LINUX)
        if (isLinuxAppImage) {
            for (const auto &a : assets) {
                const QString lower = a.name.toLower();
                if (lower.endsWith(QStringLiteral(".appimage")) && lower.contains(QStringLiteral("portable"))) {
                    outIsInPlaceAppImage = true;
                    return a;
                }
            }
            for (const auto &a : assets) {
                if (a.name.toLower().endsWith(QStringLiteral(".appimage"))) {
                    outIsInPlaceAppImage = true;
                    return a;
                }
            }
        } else {
            for (const auto &a : assets) {
                const QString lower = a.name.toLower();
                if (lower.endsWith(QStringLiteral(".deb")) && lower.contains(QStringLiteral("setup"))) {
                    return a;
                }
            }
            for (const auto &a : assets) {
                if (a.name.toLower().endsWith(QStringLiteral(".deb"))) return a;
            }
            for (const auto &a : assets) {
                if (a.name.toLower().endsWith(QStringLiteral(".appimage"))) return a;
            }
        }
#else
        Q_UNUSED(assets);
        Q_UNUSED(isLinuxAppImage);
#endif
        return ReleaseAsset{};
    }

    QString extractDesktopExecBinaryName(const QString &desktopFilePath) {
        QFile f(desktopFilePath);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
        QTextStream ts(&f);
        bool inDesktopEntry = false;
        while (!ts.atEnd()) {
            const QString line = ts.readLine().trimmed();
            if (line.isEmpty() || line.startsWith('#')) continue;
            if (line.startsWith('[')) {
                inDesktopEntry = (line == QStringLiteral("[Desktop Entry]"));
                continue;
            }
            if (!inDesktopEntry || !line.startsWith(QStringLiteral("Exec="))) continue;
            QString execVal = line.mid(5).trimmed();
            if (execVal.isEmpty()) return QString();
            // Handle quoted executable path
            QString first;
            if (execVal.startsWith('"')) {
                int end = execVal.indexOf('"', 1);
                first = (end > 1) ? execVal.mid(1, end - 1) : execVal.mid(1);
            } else {
                first = execVal.section(QRegularExpression(QStringLiteral("\\s+")), 0, 0);
            }
            return QFileInfo(first).fileName().toLower();
        }
        return QString();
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

QString MainWindow::formatLeftoverType(ZeroCore::LeftoverType type) const {
    switch (type) {
    case ZeroCore::LeftoverType::Folder:        return trText("Folder", "مجلد", "Dossier");
    case ZeroCore::LeftoverType::File:          return trText("File", "ملف", "Fichier");
    case ZeroCore::LeftoverType::RegistryKey:   return trText("Registry Key", "مفتاح سجل", "Clé de registre");
    case ZeroCore::LeftoverType::Configuration: return trText("Config", "إعدادات", "Config");
    }
    return trText("Item", "عنصر", "Élément");
}

QString MainWindow::settingsIniPath() const {
#if defined(Q_OS_WIN)
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("Zero.ini"));
#else
    QString configDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (configDir.isEmpty()) {
        configDir = QCoreApplication::applicationDirPath();
    }
    return QDir(configDir).filePath(QStringLiteral("Zero.ini"));
#endif
}

void MainWindow::loadSettings() {
    m_isDarkMode = true;
    m_rowSizeMode = 0;
    m_language = AppLanguage::English;
    QString ini = settingsIniPath();
#if !defined(Q_OS_WIN)
    if (!QFileInfo::exists(ini)) {
        const QString legacyIni = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("Zero.ini"));
        if (QFileInfo::exists(legacyIni)) ini = legacyIni;
    }
#endif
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
    QDir().mkpath(QFileInfo(ini).absolutePath());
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
                trText("Version / Date", "الإصدار / التاريخ", "Version / Date") + arrow(2)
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
    m_searchEdit->setPlaceholderText(trText("Type to find a program", "ابحث عن برنامج...", "Rechercher un programme..."));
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
    m_menuFile = mb->addMenu(QStringLiteral("&File"));
    m_actionExportHtml = m_menuFile->addAction(QStringLiteral("Export to &HTML..."), this, &MainWindow::onExportHtml, QKeySequence(Qt::CTRL | Qt::Key_S));
    m_actionExportCsv = m_menuFile->addAction(QStringLiteral("Export to &CSV..."), this, &MainWindow::onExportCsv);
    m_actionExportTxt = m_menuFile->addAction(QStringLiteral("Export to &TXT..."), this, &MainWindow::onExportTxt);
    m_menuFile->addSeparator();
    m_actionExit = m_menuFile->addAction(QStringLiteral("E&xit"), this, &QWidget::close, QKeySequence::Quit);

    // Action (dynamically populated depending on Apps vs Processes mode)
    m_menuAction = mb->addMenu(QStringLiteral("&Action"));
    connect(m_menuAction, &QMenu::aboutToShow, this, &MainWindow::rebuildActionMenu);

    // View
    m_menuView = mb->addMenu(QStringLiteral("&View"));
    m_actionDesktop = m_menuView->addAction(QStringLiteral("&Desktop Apps"), this, &MainWindow::onSwitchToDesktopApps, QKeySequence(Qt::CTRL | Qt::Key_1));
    m_actionDesktop->setCheckable(true);
    m_actionProcesses = m_menuView->addAction(QStringLiteral("&Processes"), this, &MainWindow::onSwitchToProcesses, QKeySequence(Qt::CTRL | Qt::Key_2));
    m_actionProcesses->setCheckable(true);
    m_menuView->addSeparator();
    m_actionRefreshView = m_menuView->addAction(QStringLiteral("&Refresh"), this, &MainWindow::onRefresh, QKeySequence(Qt::CTRL | Qt::Key_R));

    // Settings
    m_menuSettings = mb->addMenu(QStringLiteral("&Settings"));
    m_actionDark = m_menuSettings->addAction(QStringLiteral("&Dark Mode"), this, [this]() {
        applyDarkTheme();
        saveSettings();
    });
    m_actionDark->setCheckable(true);
    m_actionLight = m_menuSettings->addAction(QStringLiteral("&Light Mode"), this, [this]() {
        applyLightTheme();
        saveSettings();
    });
    m_actionLight->setCheckable(true);
    m_menuSettings->addSeparator();
    m_actionCompact = m_menuSettings->addAction(QStringLiteral("&Compact Cards (Small)"), this, [this]() {
        setRowSizeMode(0);
        saveSettings();
    });
    m_actionCompact->setCheckable(true);
    m_actionNormal = m_menuSettings->addAction(QStringLiteral("&Normal Cards (Medium)"), this, [this]() {
        setRowSizeMode(1);
        saveSettings();
    });
    m_actionNormal->setCheckable(true);
    m_actionLarge = m_menuSettings->addAction(QStringLiteral("&Large Cards (Expanded)"), this, [this]() {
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
    m_menuHelp = mb->addMenu(QStringLiteral("&Help"));
    m_actionCheckUpdates = m_menuHelp->addAction(QStringLiteral("&Check for Updates..."), this, &MainWindow::onCheckUpdates);
    m_menuHelp->addSeparator();
    m_actionAbout = m_menuHelp->addAction(QStringLiteral("&About Zero..."), this, &MainWindow::onAbout);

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

        QAction *actEnd = m_menuAction->addAction(trText("&End Task\tDel", "إنهاء المهمة\tDel", "&Terminer la tâche\tDel"), this, &MainWindow::onEndTask);
        actEnd->setEnabled(hasProc);
        m_menuAction->addSeparator();
        QAction *actOpen = m_menuAction->addAction(trText("&Open File Location", "فتح موقع الملف", "&Ouvrir l'emplacement du fichier"), this, &MainWindow::onOpenProcessLocation);
        actOpen->setEnabled(hasPath);
        QAction *actProps = m_menuAction->addAction(trText("&Properties", "الخصائص", "&Propriétés"), this, &MainWindow::onShowProcessProperties);
        actProps->setEnabled(hasPath);
        QAction *actSearch = m_menuAction->addAction(trText("&Search Online", "البحث عبر الإنترنت", "&Rechercher en ligne"), this, &MainWindow::onSearchProcessOnline);
        actSearch->setEnabled(hasProc);
        m_menuAction->addSeparator();
        m_menuAction->addAction(trText("&Refresh\tCtrl+R", "تحديث\tCtrl+R", "&Actualiser\tCtrl+R"), this, &MainWindow::onRefresh);
    } else {
        bool hasApp = (sel >= 0 && sel < static_cast<int>(m_apps.size()));
        bool hasFolder = hasApp && !openFolderPathForApp(m_apps[sel]).isEmpty();

        QAction *actUninstall = m_menuAction->addAction(trText("&Uninstall...\tEnter", "إلغاء التثبيت...\tEnter", "&Désinstaller...\tEnter"), this, &MainWindow::onUninstallSelected);
        actUninstall->setEnabled(hasApp);
        QAction *actForce = m_menuAction->addAction(trText("&Force Removal...\tDel", "حذف قسري...\tDel", "&Suppression forcée...\tDel"), this, &MainWindow::onForceRemoveSelected);
        actForce->setEnabled(hasApp);
        QAction *actLeftovers = m_menuAction->addAction(trText("Scan &Leftovers...", "فحص البقايا...", "Analyser les &résidus..."), this, &MainWindow::onScanLeftoversSelected);
        actLeftovers->setEnabled(hasApp);
        m_menuAction->addSeparator();
        QAction *actFolder = m_menuAction->addAction(trText("&Installation Folder", "مجلد التثبيت", "&Dossier d'installation"), this, &MainWindow::onOpenAppFolder);
        actFolder->setEnabled(hasFolder);
        QAction *actSearch = m_menuAction->addAction(trText("&Search Online...", "البحث عبر الإنترنت...", "&Rechercher en ligne..."), this, &MainWindow::onSearchAppOnline);
        actSearch->setEnabled(hasApp);
        m_menuAction->addSeparator();
        m_menuAction->addAction(trText("&Refresh\tCtrl+R", "تحديث\tCtrl+R", "&Actualiser\tCtrl+R"), this, &MainWindow::onRefresh);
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

void MainWindow::rebuildLinuxExeIconMap() {
#if defined(Q_OS_LINUX)
    m_linuxExeIconMap.clear();
    for (const auto &app : m_apps) {
        const QString icon = QString::fromStdWString(app.iconPath).trimmed();
        if (icon.isEmpty()) continue;

        const QString desktopPath = QString::fromStdWString(app.uninstallString);
        if (!desktopPath.isEmpty()) {
            const QString exeName = extractDesktopExecBinaryName(desktopPath);
            if (!exeName.isEmpty() && !m_linuxExeIconMap.contains(exeName)) {
                m_linuxExeIconMap.insert(exeName, icon);
            }
        }
        const QString appId = QString::fromStdString(app.id).toLower();
        if (!appId.isEmpty() && !appId.startsWith(QStringLiteral("desktop:"))) {
            if (!m_linuxExeIconMap.contains(appId)) m_linuxExeIconMap.insert(appId, icon);
            int lastDot = appId.lastIndexOf('.');
            if (lastDot >= 0 && lastDot + 1 < appId.size()) {
                const QString tail = appId.mid(lastDot + 1);
                if (!m_linuxExeIconMap.contains(tail)) m_linuxExeIconMap.insert(tail, icon);
            }
        }
        const QString nameLower = QString::fromStdWString(app.displayName).toLower();
        if (!nameLower.isEmpty() && !m_linuxExeIconMap.contains(nameLower)) {
            m_linuxExeIconMap.insert(nameLower, icon);
        }
    }
#endif
}

QIcon MainWindow::resolveLinuxIconName(const QString &iconName) const {
    const QString cleaned = iconName.trimmed();
    if (cleaned.isEmpty()) return QIcon();

    auto it = m_iconCache.constFind(cleaned);
    if (it != m_iconCache.constEnd()) return it.value();

    QIcon resolved;
    // 1. Direct filesystem path
    if (cleaned.contains('/') && QFileInfo::exists(cleaned)) {
        resolved = QIcon(cleaned);
    }

    // 2. Active desktop icon theme (try both raw name and extension-stripped name)
    if (resolved.isNull()) {
        QIcon themed = QIcon::fromTheme(cleaned);
        if (!themed.isNull()) resolved = themed;
    }
    const QString stripped = QFileInfo(cleaned).completeBaseName();
    if (resolved.isNull() && !stripped.isEmpty() && stripped != cleaned) {
        QIcon themed = QIcon::fromTheme(stripped);
        if (!themed.isNull()) resolved = themed;
    }

#if defined(Q_OS_LINUX)
    // 3. Direct search across standard hicolor/pixmaps/Flatpak/Snap icon directories
    if (resolved.isNull()) {
        const QString home = QDir::homePath();
        const QStringList searchRoots = {
            QStringLiteral("/usr/share/pixmaps"),
            QStringLiteral("/usr/share/icons/hicolor/scalable/apps"),
            QStringLiteral("/usr/share/icons/hicolor/256x256/apps"),
            QStringLiteral("/usr/share/icons/hicolor/128x128/apps"),
            QStringLiteral("/usr/share/icons/hicolor/96x96/apps"),
            QStringLiteral("/usr/share/icons/hicolor/64x64/apps"),
            QStringLiteral("/usr/share/icons/hicolor/48x48/apps"),
            QStringLiteral("/usr/share/icons/hicolor/32x32/apps"),
            QStringLiteral("/var/lib/flatpak/exports/share/icons/hicolor/scalable/apps"),
            QStringLiteral("/var/lib/flatpak/exports/share/icons/hicolor/256x256/apps"),
            QStringLiteral("/var/lib/flatpak/exports/share/icons/hicolor/128x128/apps"),
            QStringLiteral("/var/lib/flatpak/exports/share/icons/hicolor/64x64/apps"),
            QStringLiteral("/var/lib/flatpak/exports/share/icons/hicolor/48x48/apps"),
            home + QStringLiteral("/.local/share/flatpak/exports/share/icons/hicolor/scalable/apps"),
            home + QStringLiteral("/.local/share/flatpak/exports/share/icons/hicolor/256x256/apps"),
            home + QStringLiteral("/.local/share/flatpak/exports/share/icons/hicolor/128x128/apps"),
            home + QStringLiteral("/.local/share/icons/hicolor/scalable/apps"),
            home + QStringLiteral("/.local/share/icons/hicolor/256x256/apps"),
            home + QStringLiteral("/.local/share/icons/hicolor/128x128/apps"),
            home + QStringLiteral("/.local/share/icons/hicolor/64x64/apps"),
            home + QStringLiteral("/.local/share/icons/hicolor/48x48/apps"),
            QStringLiteral("/var/lib/snapd/desktop/icons")
        };
        const QStringList candidates = (QFileInfo(cleaned).suffix().isEmpty())
            ? QStringList{ cleaned + QStringLiteral(".svg"), cleaned + QStringLiteral(".png"), cleaned + QStringLiteral(".xpm") }
            : QStringList{ cleaned, stripped + QStringLiteral(".svg"), stripped + QStringLiteral(".png"), stripped + QStringLiteral(".xpm") };

        for (const QString &dir : searchRoots) {
            if (!QFileInfo::exists(dir)) continue;
            for (const QString &cand : candidates) {
                const QString full = dir + '/' + cand;
                if (QFileInfo::exists(full)) {
                    QIcon ic(full);
                    if (!ic.isNull()) {
                        resolved = ic;
                        break;
                    }
                }
            }
            if (!resolved.isNull()) break;
        }
    }
#endif

    m_iconCache.insert(cleaned, resolved);
    return resolved;
}

QIcon MainWindow::resolveAppIcon(const ZeroCore::AppInfo &app) const {
    const QString iconPath = QString::fromStdWString(app.iconPath).trimmed();
    if (!iconPath.isEmpty()) {
        QIcon ic = resolveLinuxIconName(iconPath);
        if (!ic.isNull()) return ic;
    }

    const QString loc = QString::fromStdWString(app.installLocation);
    if (!loc.isEmpty() && QFileInfo::exists(loc)) {
#if defined(Q_OS_MACOS)
        static QFileIconProvider provider;
        QIcon fileIcon = provider.icon(QFileInfo(loc));
        if (!fileIcon.isNull()) return fileIcon;
#else
        if (!loc.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive)) {
            static QFileIconProvider provider;
            QIcon fileIcon = provider.icon(QFileInfo(loc));
            if (!fileIcon.isNull()) return fileIcon;
        }
#endif
    }
    return QIcon::fromTheme(QStringLiteral("application-x-executable"));
}

QIcon MainWindow::resolveProcessIcon(const ZeroCore::ProcessInfo &proc) const {
    const QString iconPath = QString::fromStdWString(proc.iconPath).trimmed();
    if (!iconPath.isEmpty() && QFileInfo::exists(iconPath)) {
#if defined(Q_OS_MACOS)
        if (iconPath.endsWith(QStringLiteral(".app"), Qt::CaseInsensitive)) {
            static QFileIconProvider provider;
            QIcon bundleIcon = provider.icon(QFileInfo(iconPath));
            if (!bundleIcon.isNull()) return bundleIcon;
        }
#endif
        QIcon ic = resolveLinuxIconName(iconPath);
        if (!ic.isNull()) return ic;
    }

#if defined(Q_OS_LINUX)
    const QString exeLower = QString::fromStdWString(proc.exeName).toLower();
    const QString nameLower = QString::fromStdWString(proc.name).toLower();
    auto findMapped = [&](const QString &key) -> QIcon {
        if (key.isEmpty()) return QIcon();
        auto it = m_linuxExeIconMap.constFind(key);
        if (it != m_linuxExeIconMap.constEnd()) {
            return resolveLinuxIconName(it.value());
        }
        return QIcon();
    };
    QIcon mapped = findMapped(exeLower);
    if (mapped.isNull()) mapped = findMapped(nameLower);
    if (!mapped.isNull()) return mapped;

    // Direct icon theme lookup by executable name as fallback
    QIcon themed = resolveLinuxIconName(exeLower);
    if (!themed.isNull()) return themed;
#endif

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
    if (m_actionProcesses) m_actionProcesses->setChecked(false);
    if (m_searchEdit) m_searchEdit->setPlaceholderText(trText("Type to find a program", "ابحث عن برنامج...", "Rechercher un programme..."));
    m_table->horizontalHeader()->setFixedHeight(36);
    loadApps();
}

void MainWindow::onSwitchToProcesses() {
    m_currentMode = ViewMode::Processes;
    if (m_actionDesktop) m_actionDesktop->setChecked(false);
    if (m_actionProcesses) m_actionProcesses->setChecked(true);
    if (m_searchEdit) m_searchEdit->setPlaceholderText(trText("Type to find a process", "ابحث عن عملية...", "Rechercher un processus..."));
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
        trText("Name", "الاسم", "Nom") + arrow(0),
        cpuPct + QStringLiteral("\n") + trText("CPU", "المعالج", "CPU") + arrow(1),
        memPct + QStringLiteral("\n") + trText("Memory", "الذاكرة", "Mémoire") + arrow(2),
        diskPct + QStringLiteral("\n") + trText("Disk", "القرص", "Disque") + arrow(3),
        netPct + QStringLiteral("\n") + trText("Network", "الشبكة", "Réseau") + arrow(4)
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
        loadApps();
        return;
    }

    if (logicalIndex == 1 || logicalIndex == 2) {
        QMenu menu(this);
        QAction *actDesc = menu.addAction(logicalIndex == 1
            ? trText("Sort Largest to Smallest", "ترتيب من الأكبر إلى الأصغر", "Trier du plus grand au plus petit")
            : trText("Sort Newest to Oldest", "ترتيب من الأحدث إلى الأقدم", "Trier du plus récent au plus ancien"));
        QAction *actAsc = menu.addAction(logicalIndex == 1
            ? trText("Sort Smallest to Largest", "ترتيب من الأصغر إلى الأكبر", "Trier du plus petit au plus grand")
            : trText("Sort Oldest to Newest", "ترتيب من الأقدم إلى الأحدث", "Trier du plus ancien au plus récent"));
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
            loadApps();
        } else if (chosen == actAsc) {
            m_appSortColumn = logicalIndex;
            m_appSortAscending = true;
            sortApps();
            loadApps();
        }
    }
}

void MainWindow::loadApps() {
    if (!m_scanner) return;
    m_iconCache.clear();
    m_apps = m_scanner->EnumerateDesktopApps();
    sortApps();
    rebuildLinuxExeIconMap();

    auto arrow = [&](int col) -> QString {
        if (m_appSortColumn != col) return QString();
        return m_appSortAscending ? QStringLiteral("  \u25B4") : QStringLiteral("  \u25BE");
    };

    m_table->setUpdatesEnabled(false);
    m_table->clear();
    m_table->setColumnCount(3);
    m_table->setHorizontalHeaderLabels({
        trText("Program Name", "اسم البرنامج", "Nom du programme") + arrow(0),
        trText("Size", "الحجم", "Taille") + arrow(1),
        trText("Version / Date", "الإصدار / التاريخ", "Version / Date") + arrow(2)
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

        const std::wstring col2 = !app.version.empty() ? app.version : app.installDate;
        auto *item2 = new QTableWidgetItem(QString::fromStdWString(col2.empty() ? L"-" : col2));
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
        m_statusLabel->setText(trText(
            "%1 processes (CPU: %2, Memory: %3 / %4)",
            "%1 عملية (المعالج: %2، الذاكرة: %3 / %4)",
            "%1 processus (CPU : %2, Mémoire : %3 / %4)")
            .arg(visibleCount)
            .arg(QString::fromStdWString(ZeroCore::IProcessEngine::FormatPercent(m_sysStats.totalCpuPercent)))
            .arg(QString::fromStdWString(ZeroCore::IProcessEngine::FormatMemory(m_sysStats.usedPhysMemBytes)))
            .arg(QString::fromStdWString(ZeroCore::IProcessEngine::FormatMemory(m_sysStats.totalPhysMemBytes))));
    } else if (totalBytes > 0) {
        m_statusLabel->setText(trText(
            "%1 programs of %2 size in total",
            "%1 برنامج بإجمالي حجم %2",
            "%1 programmes pour une taille totale de %2")
            .arg(visibleCount)
            .arg(formatBytes(totalBytes)));
    } else {
        m_statusLabel->setText(trText(
            "%1 programs",
            "%1 برنامج",
            "%1 programmes")
            .arg(visibleCount));
    }
}

void MainWindow::onRefresh() {
    if (m_currentMode == ViewMode::Processes) loadProcesses();
    else loadApps();
}

void MainWindow::showLeftoversDialog(const ZeroCore::AppInfo &app) {
    if (!m_cleaner) return;

    const QString appName = QString::fromStdWString(app.displayName);

    // Run leftover scan asynchronously so the UI never freezes
    auto scannedItems = std::make_shared<std::vector<ZeroCore::LeftoverItem>>();
    auto scanDone = std::make_shared<std::atomic<bool>>(false);
    ZeroCore::ILeftoverCleaner *cleanerPtr = m_cleaner.get();

    QDialog progressDlg(this);
    progressDlg.setWindowTitle(trText("Scanning Leftovers", "فحص البقايا", "Analyse des résidus"));
    progressDlg.setFixedSize(380, 110);
    auto *pLayout = new QVBoxLayout(&progressDlg);
    pLayout->setContentsMargins(18, 16, 18, 16);
    auto *pLabel = new QLabel(trText(
        "Scanning for leftover files for %1...",
        "جارٍ البحث عن بقايا %1...",
        "Recherche des fichiers résiduels pour %1...").arg(appName), &progressDlg);
    pLabel->setWordWrap(true);
    auto *pBar = new QProgressBar(&progressDlg);
    pBar->setRange(0, 0);
    pLayout->addWidget(pLabel);
    pLayout->addWidget(pBar);

    QPointer<QDialog> pDlgPtr(&progressDlg);
    QThread *worker = QThread::create([cleanerPtr, app, scannedItems, scanDone, pDlgPtr]() {
        *scannedItems = cleanerPtr->ScanLeftovers(app);
        scanDone->store(true);
        if (pDlgPtr) {
            QMetaObject::invokeMethod(pDlgPtr.data(), [pDlgPtr]() {
                if (pDlgPtr) pDlgPtr->accept();
            }, Qt::QueuedConnection);
        }
    });
    worker->start();
    progressDlg.exec();
    worker->wait();
    delete worker;

    if (!scanDone->load()) return;
    std::vector<ZeroCore::LeftoverItem> items = std::move(*scannedItems);
    if (items.empty()) {
        QMessageBox::information(this,
            trText("Leftover Scan", "فحص البقايا", "Analyse des résidus"),
            trText("No leftover files or configuration entries were found for %1.",
                   "لم يتم العثور على ملفات أو إعدادات متبقية لـ %1.",
                   "Aucun fichier ou paramètre résiduel trouvé pour %1.").arg(appName));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(trText(
        "Leftover Files Found - %1",
        "تم العثور على بقايا - %1",
        "Fichiers résiduels trouvés - %1").arg(appName));
    dlg.resize(780, 460);

    auto *layout = new QVBoxLayout(&dlg);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(10);

    auto *infoLbl = new QLabel(trText(
        "Zero found %1 leftover item(s) for %2. Review and select items to move to Trash:",
        "عثر Zero على %1 عنصر متبقٍ لـ %2. راجع العناصر المحددة لنقلها إلى سلة المهملات:",
        "Zero a trouvé %1 élément(s) résiduel(s) pour %2. Sélectionnez ceux à placer dans la corbeille :")
            .arg(items.size())
            .arg(appName),
        &dlg);
    infoLbl->setWordWrap(true);
    layout->addWidget(infoLbl);

    auto *list = new QTableWidget(&dlg);
    list->setColumnCount(3);
    list->setHorizontalHeaderLabels({
        trText("Type", "النوع", "Type"),
        trText("Path", "المسار", "Chemin"),
        trText("Size", "الحجم", "Taille")
    });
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
    auto *btnAll = new QPushButton(trText("Select All", "تحديد الكل", "Tout sélectionner"), &dlg);
    auto *btnNone = new QPushButton(trText("Deselect All", "إلغاء التحديد", "Tout désélectionner"), &dlg);
    auto *btnDelete = new QPushButton(trText("Move to Trash", "نقل إلى السلة", "Mettre à la corbeille"), &dlg);
    auto *btnClose = new QPushButton(trText("Close", "إغلاق", "Fermer"), &dlg);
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
            QMessageBox::information(&dlg,
                trText("Leftover Cleaner", "منظف البقايا", "Nettoyeur de résidus"),
                trText("Please select at least one item to remove.",
                       "يرجى تحديد عنصر واحد على الأقل للحذف.",
                       "Veuillez sélectionner au moins un élément."));
            return;
        }
        if (QMessageBox::warning(&dlg,
                trText("Confirm Removal", "تأكيد النقل", "Confirmer la suppression"),
                trText("Move the %1 selected leftover item(s) to Trash?",
                       "هل تريد نقل %1 عنصر محدد إلى سلة المهملات؟",
                       "Déplacer les %1 élément(s) sélectionné(s) vers la corbeille ?").arg(checkedCount),
                QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
            return;
        }

        // Trash-first cleanup (safe and reversible on both Linux and macOS)
        std::vector<ZeroCore::LeftoverItem> failedTrash;
        QString trashErrors;
        for (const auto &it : items) {
            if (!it.selected) continue;
            const QString p = QString::fromStdWString(it.path);
            if (!QFileInfo::exists(p)) continue;
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
            if (!QFile::moveToTrash(p)) {
                failedTrash.push_back(it);
                trashErrors += p + QStringLiteral("\n");
            }
#else
            failedTrash.push_back(it);
            trashErrors += p + QStringLiteral("\n");
#endif
        }

        if (failedTrash.empty()) {
            QMessageBox::information(&dlg,
                trText("Success", "تم بنجاح", "Succès"),
                trText("All selected leftover items were moved to Trash.",
                       "تم نقل جميع العناصر المحددة إلى سلة المهملات.",
                       "Tous les éléments sélectionnés ont été déplacés vers la corbeille."));
            dlg.accept();
            return;
        }

        if (QMessageBox::warning(&dlg,
                trText("Trash Unavailable", "تعذر النقل للسلة", "Corbeille indisponible"),
                trText("Could not move %1 item(s) to Trash:\n%2\nPermanently delete them instead?",
                       "تعذّر نقل %1 عنصر إلى سلة المهملات:\n%2\nهل تريد حذفها نهائياً؟",
                       "Impossible de placer %1 élément(s) dans la corbeille :\n%2\nLes supprimer définitivement ?")
                    .arg(failedTrash.size()).arg(trashErrors),
                QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
            std::string err;
            if (m_cleaner->CleanItems(failedTrash, err)) {
                QMessageBox::information(&dlg,
                    trText("Success", "تم بنجاح", "Succès"),
                    trText("All selected leftover items have been removed.",
                           "تم حذف جميع العناصر المحددة بنجاح.",
                           "Tous les éléments sélectionnés ont été supprimés."));
            } else {
                QMessageBox::warning(&dlg,
                    trText("Partial Cleanup", "تنظيف جزئي", "Nettoyage partiel"),
                    trText("Some items could not be removed:\n%1",
                           "تعذّر حذف بعض العناصر:\n%1",
                           "Certains éléments n'ont pas pu être supprimés :\n%1")
                        .arg(QString::fromStdString(err)));
            }
        }
        dlg.accept();
    });

    dlg.exec();
}

void MainWindow::onUninstallSelected() {
    if (m_currentMode == ViewMode::Processes || !m_scanner) return;
    int idx = getSelectedIndex();
    if (idx < 0 || idx >= static_cast<int>(m_apps.size())) return;
    const auto app = m_apps[idx];
    const QString appName = QString::fromStdWString(app.displayName);

    if (QMessageBox::question(this,
            trText("Uninstall", "إلغاء التثبيت", "Désinstaller"),
            trText("Run uninstaller for %1?",
                   "هل تريد تشغيل أداة إلغاء التثبيت لـ %1؟",
                   "Lancer la désinstallation de %1 ?").arg(appName)) != QMessageBox::Yes) {
        return;
    }

    auto okFlag = std::make_shared<bool>(false);
    auto errMsg = std::make_shared<std::string>();
    ZeroCore::IAppScanner *scannerPtr = m_scanner.get();

    QDialog progressDlg(this, Qt::Dialog | Qt::CustomizeWindowHint | Qt::WindowTitleHint);
    progressDlg.setWindowTitle(trText("Uninstalling", "إلغاء التثبيت", "Désinstallation"));
    progressDlg.setFixedSize(380, 110);
    auto *pLayout = new QVBoxLayout(&progressDlg);
    pLayout->setContentsMargins(18, 16, 18, 16);
    auto *pLabel = new QLabel(trText("Uninstalling %1...", "جارٍ إلغاء تثبيت %1...", "Désinstallation de %1...").arg(appName), &progressDlg);
    pLabel->setWordWrap(true);
    auto *pBar = new QProgressBar(&progressDlg);
    pBar->setRange(0, 0);
    pLayout->addWidget(pLabel);
    pLayout->addWidget(pBar);

    QPointer<QDialog> pDlgPtr(&progressDlg);
    QThread *worker = QThread::create([scannerPtr, app, okFlag, errMsg, pDlgPtr]() {
        *okFlag = scannerPtr->LaunchUninstall(app, *errMsg);
        if (pDlgPtr) {
            QMetaObject::invokeMethod(pDlgPtr.data(), [pDlgPtr]() {
                if (pDlgPtr) pDlgPtr->accept();
            }, Qt::QueuedConnection);
        }
    });
    worker->start();
    progressDlg.exec();
    worker->wait();
    delete worker;

    if (!*okFlag) {
        QMessageBox::warning(this,
            trText("Uninstall Failed", "فشل إلغاء التثبيت", "Échec de la désinstallation"),
            errMsg->empty()
                ? trText("Failed to uninstall %1.", "فشل إلغاء تثبيت %1.", "Impossible de désinstaller %1.").arg(appName)
                : QString::fromStdString(*errMsg));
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
    const QString appName = QString::fromStdWString(app.displayName);

    if (QMessageBox::warning(this,
            trText("Force Removal", "حذف قسري", "Suppression forcée"),
            trText("Force remove %1 and scan for leftover files?",
                   "هل تريد الحذف القسري لـ %1 وفحص بقاياه؟",
                   "Forcer la suppression de %1 et rechercher les résidus ?").arg(appName),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    auto errMsg = std::make_shared<std::string>();
    ZeroCore::IAppScanner *scannerPtr = m_scanner.get();

    QDialog progressDlg(this, Qt::Dialog | Qt::CustomizeWindowHint | Qt::WindowTitleHint);
    progressDlg.setWindowTitle(trText("Force Removal", "حذف قسري", "Suppression forcée"));
    progressDlg.setFixedSize(380, 110);
    auto *pLayout = new QVBoxLayout(&progressDlg);
    pLayout->setContentsMargins(18, 16, 18, 16);
    auto *pLabel = new QLabel(trText("Force removing %1...", "جارٍ الحذف القسري لـ %1...", "Suppression forcée de %1...").arg(appName), &progressDlg);
    pLabel->setWordWrap(true);
    auto *pBar = new QProgressBar(&progressDlg);
    pBar->setRange(0, 0);
    pLayout->addWidget(pLabel);
    pLayout->addWidget(pBar);

    QPointer<QDialog> pDlgPtr(&progressDlg);
    QThread *worker = QThread::create([scannerPtr, app, errMsg, pDlgPtr]() {
        scannerPtr->ForceRemove(app, *errMsg);
        if (pDlgPtr) {
            QMetaObject::invokeMethod(pDlgPtr.data(), [pDlgPtr]() {
                if (pDlgPtr) pDlgPtr->accept();
            }, Qt::QueuedConnection);
        }
    });
    worker->start();
    progressDlg.exec();
    worker->wait();
    delete worker;

    if (!errMsg->empty()) {
        QMessageBox::warning(this,
            trText("Force Removal Notice", "تنبيه الحذف القسري", "Avis de suppression forcée"),
            QString::fromStdString(*errMsg));
    }
    showLeftoversDialog(app);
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

    QString msg = trText(
        "Are you sure you want to end process '%1'",
        "هل أنت متأكد من إنهاء العملية '%1'",
        "Voulez-vous vraiment terminer le processus '%1'").arg(QString::fromStdWString(proc.name));
    if (proc.instanceCount > 1) {
        msg += trText(" (%1 instances)", " (%1 نسخة)", " (%1 instances)").arg(proc.instanceCount);
    }
    msg += (m_language == AppLanguage::Arabic) ? QString::fromUtf8("؟") : QStringLiteral("?");

    if (QMessageBox::warning(this,
            trText("End Task - Zero", "إنهاء المهمة - Zero", "Terminer la tâche - Zero"),
            msg, QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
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

    QString details = trText(
        "Name: %1\nPID: %2\nInstances: %3\nCPU: %4\nMemory: %5\nDisk: %6\nNetwork: %7",
        "الاسم: %1\nمعرّف العملية: %2\nالنسخ: %3\nالمعالج: %4\nالذاكرة: %5\nالقرص: %6\nالشبكة: %7",
        "Nom : %1\nPID : %2\nInstances : %3\nCPU : %4\nMémoire : %5\nDisque : %6\nRéseau : %7")
        .arg(QString::fromStdWString(proc.name))
        .arg(proc.pid)
        .arg(proc.instanceCount)
        .arg(QString::fromStdWString(proc.cpuText))
        .arg(QString::fromStdWString(proc.memoryText))
        .arg(QString::fromStdWString(proc.diskText))
        .arg(QString::fromStdWString(proc.networkText));
    if (!path.isEmpty()) {
        details += trText("\nPath: %1", "\nالمسار: %1", "\nChemin : %1").arg(path);
        if (fi.exists()) {
            details += trText(
                "\nFile Size: %1\nModified: %2",
                "\nحجم الملف: %1\nتاريخ التعديل: %2",
                "\nTaille du fichier : %1\nModifié : %2")
                .arg(formatBytes(static_cast<uint64_t>(fi.size())))
                .arg(fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
        }
    }
    QMessageBox::information(this,
        trText("Process Properties", "خصائص العملية", "Propriétés du processus"),
        details);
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
    QString path = QFileDialog::getSaveFileName(this,
        trText("Export to HTML", "تصدير إلى HTML", "Exporter en HTML"),
        defaultName,
        trText("HTML Files (*.html)", "ملفات HTML (*.html)", "Fichiers HTML (*.html)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this,
            trText("Export Failed", "فشل التصدير", "Échec de l'export"),
            trText("Unable to write file:\n%1", "تعذرت كتابة الملف:\n%1", "Impossible d'écrire le fichier :\n%1").arg(path));
        return;
    }

    QString html;
    const QString langAttr = (m_language == AppLanguage::Arabic) ? QStringLiteral("ar' dir='rtl")
                           : (m_language == AppLanguage::French) ? QStringLiteral("fr")
                           : QStringLiteral("en");
    const QString title = (m_currentMode == ViewMode::Processes)
        ? trText("Running Processes", "العمليات قيد التشغيل", "Processus en cours")
        : trText("Installed Programs", "البرامج المثبّتة", "Programmes installés");
    const size_t count = (m_currentMode == ViewMode::Processes) ? m_procs.size() : m_apps.size();
    html += QStringLiteral("<!DOCTYPE html><html lang='%1'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>Zero - %2</title>").arg(langAttr, title);
    html += QStringLiteral("<style>body{font-family:'Segoe UI',system-ui,sans-serif;background:#141A24;color:#E2E8F0;margin:0;padding:28px;}");
    html += QStringLiteral(".card{background:#1A212D;border:1px solid #283548;border-top:3px solid #0078D7;border-radius:8px;overflow:hidden;}");
    html += QStringLiteral(".header{padding:18px 22px;background:#1A212D;border-bottom:1px solid #283548;display:flex;justify-content:space-between;align-items:center;}");
    html += QStringLiteral(".header h1{margin:0;font-size:20px;color:#E2E8F0;font-weight:600;}.header span{color:#8D9BB0;font-size:13px;}");
    html += QStringLiteral("table{width:100%;border-collapse:collapse;}th,td{padding:10px 16px;border-bottom:1px solid #283548;text-align:start;font-size:13px;}");
    html += QStringLiteral("th{background:#1A212D;color:#CBD5E1;font-weight:600;border-bottom:2px solid #283548;}");
    html += QStringLiteral("tbody tr:nth-child(odd){background:#141A24;}tbody tr:nth-child(even){background:#1C2433;}tbody tr:hover{background:#0078D7;color:#FFFFFF;}");
    html += QStringLiteral("tbody tr:last-child td{border-bottom:none;}.num{text-align:end;white-space:nowrap;}</style></head><body>");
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
            const std::wstring col2 = !a.version.empty() ? a.version : a.installDate;
            html += QStringLiteral("<tr><td>%1</td><td class='num'>%2</td><td>%3</td></tr>")
                .arg(QString::fromStdWString(a.displayName).toHtmlEscaped(),
                     QString::fromStdWString(a.sizeFormatted.empty() ? L"-" : a.sizeFormatted).toHtmlEscaped(),
                     QString::fromStdWString(col2.empty() ? L"-" : col2).toHtmlEscaped());
        }
    }
    html += QStringLiteral("</tbody></table></div></body></html>");
    file.write(html.toUtf8());
    file.close();
    QMessageBox::information(this,
        trText("Export Complete", "اكتمل التصدير", "Export terminé"),
        trText("Saved HTML report to:\n%1", "تم حفظ تقرير HTML في:\n%1", "Rapport HTML enregistré dans :\n%1").arg(path));
}

void MainWindow::onExportCsv() {
    QString defaultName = (m_currentMode == ViewMode::Processes)
        ? QStringLiteral("Zero_Processes.csv")
        : QStringLiteral("Zero_Programs.csv");
    QString path = QFileDialog::getSaveFileName(this,
        trText("Export to CSV", "تصدير إلى CSV", "Exporter en CSV"),
        defaultName,
        trText("CSV Files (*.csv)", "ملفات CSV (*.csv)", "Fichiers CSV (*.csv)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this,
            trText("Export Failed", "فشل التصدير", "Échec de l'export"),
            trText("Unable to write file:\n%1", "تعذرت كتابة الملف:\n%1", "Impossible d'écrire le fichier :\n%1").arg(path));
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
            const std::wstring col2 = !a.version.empty() ? a.version : a.installDate;
            csv += QStringLiteral("%1,%2,%3\n")
                .arg(formatCsvField(QString::fromStdWString(a.displayName)),
                     formatCsvField(QString::fromStdWString(a.sizeFormatted.empty() ? L"-" : a.sizeFormatted)),
                     formatCsvField(QString::fromStdWString(col2.empty() ? L"-" : col2)));
        }
    }
    file.write(csv.toUtf8());
    file.close();
    QMessageBox::information(this,
        trText("Export Complete", "اكتمل التصدير", "Export terminé"),
        trText("Saved CSV report to:\n%1", "تم حفظ تقرير CSV في:\n%1", "Rapport CSV enregistré dans :\n%1").arg(path));
}

void MainWindow::onExportTxt() {
    QString defaultName = (m_currentMode == ViewMode::Processes)
        ? QStringLiteral("Zero_Processes.txt")
        : QStringLiteral("Zero_Programs.txt");
    QString path = QFileDialog::getSaveFileName(this,
        trText("Export to TXT", "تصدير إلى TXT", "Exporter en TXT"),
        defaultName,
        trText("Text Files (*.txt)", "ملفات نصية (*.txt)", "Fichiers texte (*.txt)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this,
            trText("Export Failed", "فشل التصدير", "Échec de l'export"),
            trText("Unable to write file:\n%1", "تعذرت كتابة الملف:\n%1", "Impossible d'écrire le fichier :\n%1").arg(path));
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
    QMessageBox::information(this,
        trText("Export Complete", "اكتمل التصدير", "Export terminé"),
        trText("Saved TXT report to:\n%1", "تم حفظ تقرير TXT في:\n%1", "Rapport TXT enregistré dans :\n%1").arg(path));
}

void MainWindow::onCheckUpdates() {
    QDialog dlg(this);
    dlg.setWindowTitle(trText("Check for Updates", "التحقق من التحديثات", "Vérifier les mises à jour"));
    dlg.setFixedSize(480, 235);

    const QString bg      = m_isDarkMode ? QStringLiteral("#141A24") : QStringLiteral("#FFFFFF");
    const QString cardBg  = m_isDarkMode ? QStringLiteral("#1A212D") : QStringLiteral("#F2F4F7");
    const QString border  = m_isDarkMode ? QStringLiteral("#283548") : QStringLiteral("#DADDE2");
    const QString txt     = m_isDarkMode ? QStringLiteral("#E2E8F0") : QStringLiteral("#202020");
    const QString muted   = m_isDarkMode ? QStringLiteral("#8D9BB0") : QStringLiteral("#737373");
    const QString secBg   = m_isDarkMode ? QStringLiteral("#222C3D") : QStringLiteral("#F2F4F7");

    dlg.setStyleSheet(QStringLiteral(
        "QDialog { background: %1; }"
        "QFrame#updCard { background: %2; border: 1px solid %3; border-radius: 8px; }"
        "QLabel#updTitle { color: %4; font-size: 16px; font-weight: 700; }"
        "QLabel#updSub { color: %5; font-size: 12px; }"
        "QLabel#updBody { color: %4; font-size: 13px; }"
        "QProgressBar { background: %1; border: 1px solid %3; border-radius: 5px; height: 10px; text-align: center; }"
        "QProgressBar::chunk { background: #0078D7; border-radius: 4px; }"
        "QPushButton#btnPrimary { background: #0078D7; color: #FFFFFF; border: 1px solid #2896FF; border-radius: 15px; padding: 6px 18px; font-weight: 700; }"
        "QPushButton#btnPrimary:hover { background: #188CEB; }"
        "QPushButton#btnSecondary { background: %6; color: %4; border: 1px solid %3; border-radius: 15px; padding: 6px 16px; }"
        "QPushButton#btnSecondary:hover { border-color: #0078D7; }"
    ).arg(bg, cardBg, border, txt, muted, secBg));

    auto *vbox = new QVBoxLayout(&dlg);
    vbox->setContentsMargins(18, 18, 18, 18);
    vbox->setSpacing(12);

    auto *card = new QFrame(&dlg);
    card->setObjectName(QStringLiteral("updCard"));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(16, 14, 16, 14);
    cardLayout->setSpacing(8);

    auto *titleLbl = new QLabel(trText("Checking for updates...", "جارٍ التحقق من التحديثات...", "Vérification des mises à jour..."), card);
    titleLbl->setObjectName(QStringLiteral("updTitle"));
    auto *subLbl = new QLabel(trText("Current version: %1", "الإصدار الحالي: %1", "Version actuelle : %1")
        .arg(QString::fromLatin1(APP_VERSION_STR)), card);
    subLbl->setObjectName(QStringLiteral("updSub"));
    auto *bodyLbl = new QLabel(trText("Connecting to GitHub...", "جارٍ الاتصال بـ GitHub...", "Connexion à GitHub..."), card);
    bodyLbl->setObjectName(QStringLiteral("updBody"));
    bodyLbl->setWordWrap(true);
    auto *bar = new QProgressBar(card);
    bar->setRange(0, 0);
    bar->setTextVisible(false);

    cardLayout->addWidget(titleLbl);
    cardLayout->addWidget(subLbl);
    cardLayout->addWidget(bodyLbl);
    cardLayout->addWidget(bar);
    cardLayout->addStretch(1);
    vbox->addWidget(card, 1);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnPrimary = new QPushButton(&dlg);
    btnPrimary->setObjectName(QStringLiteral("btnPrimary"));
    btnPrimary->setVisible(false);
    auto *btnReleases = new QPushButton(trText("Open Releases", "فتح الإصدارات", "Ouvrir les versions"), &dlg);
    btnReleases->setObjectName(QStringLiteral("btnSecondary"));
    btnReleases->setVisible(false);
    auto *btnCancel = new QPushButton(trText("Cancel", "إلغاء", "Annuler"), &dlg);
    btnCancel->setObjectName(QStringLiteral("btnSecondary"));

    btnRow->addWidget(btnReleases);
    btnRow->addWidget(btnPrimary);
    btnRow->addWidget(btnCancel);
    vbox->addLayout(btnRow);

    QNetworkAccessManager nam;
    QPointer<QNetworkReply> activeReply;
    QString releasePageUrl = QString::fromLatin1(GITHUB_RELEASES_URL);
    QString checksumAssetUrl;
    ReleaseAsset chosenAsset;
    bool isInPlaceAppImage = false;
    const QString appImagePath = qEnvironmentVariable("APPIMAGE");
    const bool runningAsAppImage = !appImagePath.isEmpty() && QFileInfo::exists(appImagePath);

    auto abortActiveReply = [&]() {
        if (activeReply) {
            QNetworkReply *r = activeReply.data();
            activeReply.clear();
            r->abort();
            r->deleteLater();
        }
    };

    connect(btnReleases, &QPushButton::clicked, &dlg, [&]() {
        QDesktopServices::openUrl(QUrl(releasePageUrl));
    });
    connect(btnCancel, &QPushButton::clicked, &dlg, [&]() {
        abortActiveReply();
        dlg.reject();
    });
    connect(&dlg, &QDialog::finished, &dlg, [&]() {
        abortActiveReply();
    });

    auto startDownload = [&](const QString &expectedSha256) {
        if (chosenAsset.downloadUrl.isEmpty()) {
            QDesktopServices::openUrl(QUrl(releasePageUrl));
            dlg.accept();
            return;
        }

        const QString destPath = isInPlaceAppImage
            ? (appImagePath + QStringLiteral(".download.tmp"))
            : QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).isEmpty()
                   ? QDir::homePath()
                   : QStandardPaths::writableLocation(QStandardPaths::DownloadLocation))
                .filePath(chosenAsset.name);

        QDir().mkpath(QFileInfo(destPath).absolutePath());
        QFile::remove(destPath);
        auto outFile = std::make_shared<QFile>(destPath);
        if (!outFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            titleLbl->setText(trText("Update Failed", "فشل التحديث", "Échec de la mise à jour"));
            bodyLbl->setText(trText("Unable to write update file:\n%1", "تعذرت كتابة ملف التحديث:\n%1", "Impossible d'écrire le fichier :\n%1").arg(destPath));
            bar->setVisible(false);
            btnPrimary->setVisible(false);
            btnReleases->setVisible(true);
            btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
            return;
        }

        btnPrimary->setVisible(false);
        btnReleases->setVisible(false);
        btnCancel->setText(trText("Cancel", "إلغاء", "Annuler"));
        titleLbl->setText(trText("Downloading update...", "جارٍ تنزيل التحديث...", "Téléchargement de la mise à jour..."));
        bodyLbl->setText(chosenAsset.name);
        bar->setVisible(true);
        bar->setRange(0, 100);
        bar->setValue(0);

        QNetworkRequest dlReq{QUrl(chosenAsset.downloadUrl)};
        dlReq.setRawHeader("User-Agent", APP_USER_AGENT);
        dlReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

        QNetworkReply *dlReply = nam.get(dlReq);
        activeReply = dlReply;

        connect(dlReply, &QNetworkReply::readyRead, &dlg, [dlReply, outFile]() {
            outFile->write(dlReply->readAll());
        });
        connect(dlReply, &QNetworkReply::downloadProgress, &dlg, [bar, bodyLbl, chosenAsset](qint64 recvd, qint64 total) {
            if (total > 0) {
                bar->setRange(0, 100);
                bar->setValue(static_cast<int>((recvd * 100) / total));
                bodyLbl->setText(QStringLiteral("%1 (%2 / %3)")
                    .arg(chosenAsset.name,
                         formatBytes(static_cast<uint64_t>(recvd)),
                         formatBytes(static_cast<uint64_t>(total))));
            } else {
                bar->setRange(0, 0);
                bodyLbl->setText(QStringLiteral("%1 (%2)").arg(chosenAsset.name, formatBytes(static_cast<uint64_t>(recvd))));
            }
        });
        connect(dlReply, &QNetworkReply::finished, &dlg, [&, dlReply, outFile, destPath, expectedSha256]() {
            if (activeReply.data() == dlReply) activeReply.clear();
            const bool netErr = (dlReply->error() != QNetworkReply::NoError);
            const QString errStr = dlReply->errorString();
            outFile->write(dlReply->readAll());
            outFile->close();
            dlReply->deleteLater();

            if (netErr) {
                QFile::remove(destPath);
                if (!dlg.isVisible()) return;
                titleLbl->setText(trText("Download Failed", "فشل التنزيل", "Échec du téléchargement"));
                bodyLbl->setText(errStr);
                bar->setVisible(false);
                btnReleases->setVisible(true);
                btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
                return;
            }

            // SHA-256 verification when digest or checksum asset is provided
            if (!expectedSha256.isEmpty()) {
                const QString actual = computeFileSha256(destPath);
                if (actual.isEmpty() || actual != expectedSha256) {
                    QFile::remove(destPath);
                    titleLbl->setText(trText("Verification Failed", "فشل التحقق", "Échec de la vérification"));
                    bodyLbl->setText(trText("Update failed SHA-256 integrity verification.",
                                            "فشل التحقق من سلامة ملف التحديث عبر SHA-256.",
                                            "La vérification d'intégrité SHA-256 a échoué."));
                    bar->setVisible(false);
                    btnReleases->setVisible(true);
                    btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
                    return;
                }
            }

            if (isInPlaceAppImage) {
                if (!isValidElfBinary(destPath)) {
                    QFile::remove(destPath);
                    titleLbl->setText(trText("Invalid Update File", "ملف تحديث غير صالح", "Fichier de mise à jour invalide"));
                    bodyLbl->setText(trText("Downloaded file is not a valid Linux executable.",
                                            "الملف الذي تم تنزيله ليس ملف Linux تنفيذياً صالحاً.",
                                            "Le fichier téléchargé n'est pas un exécutable Linux valide."));
                    bar->setVisible(false);
                    btnReleases->setVisible(true);
                    btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
                    return;
                }

                QFile::setPermissions(destPath,
                    QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                    QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                    QFileDevice::ReadOther | QFileDevice::ExeOther);

                const QString backupPath = appImagePath + QStringLiteral(".old");
                QFile::remove(backupPath);
                if (!QFile::rename(appImagePath, backupPath)) {
                    QFile::remove(destPath);
                    titleLbl->setText(trText("Update Failed", "فشل التحديث", "Échec de la mise à jour"));
                    bodyLbl->setText(trText("Could not replace the running AppImage. Check write permissions.",
                                            "تعذّر استبدال ملف AppImage. تحقق من صلاحيات الكتابة.",
                                            "Impossible de remplacer l'AppImage. Vérifiez les permissions."));
                    bar->setVisible(false);
                    btnReleases->setVisible(true);
                    btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
                    return;
                }
                if (!QFile::rename(destPath, appImagePath)) {
                    QFile::rename(backupPath, appImagePath);
                    QFile::remove(destPath);
                    titleLbl->setText(trText("Update Failed", "فشل التحديث", "Échec de la mise à jour"));
                    bodyLbl->setText(trText("Failed to finalize AppImage replacement.",
                                            "فشل إكمال استبدال ملف AppImage.",
                                            "Échec du remplacement final de l'AppImage."));
                    bar->setVisible(false);
                    btnReleases->setVisible(true);
                    btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
                    return;
                }
                QFile::remove(backupPath);

                // Relaunch updated AppImage
                QProcess::startDetached(appImagePath, QStringList());
                dlg.accept();
                qApp->quit();
                return;
            }

            // macOS DMG or Linux DEB: reveal/open downloaded installer package
            bar->setVisible(false);
            titleLbl->setText(trText("Download Complete", "اكتمل التنزيل", "Téléchargement terminé"));
            bodyLbl->setText(trText("Saved update to:\n%1", "تم حفظ التحديث في:\n%1", "Mise à jour enregistrée dans :\n%1").arg(destPath));
            btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
            QDesktopServices::openUrl(QUrl::fromLocalFile(destPath));
        });
    };

    auto beginDownloadWithOptionalChecksum = [&]() {
        if (!chosenAsset.sha256.isEmpty() || checksumAssetUrl.isEmpty()) {
            startDownload(chosenAsset.sha256);
            return;
        }
        QNetworkRequest chkReq{QUrl(checksumAssetUrl)};
        chkReq.setRawHeader("User-Agent", APP_USER_AGENT);
        chkReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        QNetworkReply *chkReply = nam.get(chkReq);
        activeReply = chkReply;
        connect(chkReply, &QNetworkReply::finished, &dlg, [&, chkReply]() {
            if (activeReply.data() == chkReply) activeReply.clear();
            QString sha;
            if (chkReply->error() == QNetworkReply::NoError) {
                sha = parseSha256FromChecksumText(chkReply->readAll(), chosenAsset.name);
            }
            chkReply->deleteLater();
            startDownload(sha);
        });
    };

    // Initial async GitHub API request (no external curl dependency!)
    QNetworkRequest req{QUrl(QString::fromLatin1(GITHUB_API_LATEST))};
    req.setRawHeader("User-Agent", APP_USER_AGENT);
    req.setRawHeader("Accept", "application/vnd.github.v3+json");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply *reply = nam.get(req);
    activeReply = reply;

    connect(reply, &QNetworkReply::finished, &dlg, [&, reply]() {
        if (activeReply.data() == reply) activeReply.clear();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError err = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray payload = reply->readAll();
        reply->deleteLater();

        if (!dlg.isVisible()) return;
        bar->setVisible(false);

        if (httpStatus == 404) {
            titleLbl->setText(trText("Up to Date", "محدّث", "À jour"));
            bodyLbl->setText(trText("You are using the latest version of Zero (%1).",
                                    "أنت تستخدم أحدث إصدار من Zero (%1).",
                                    "Vous utilisez la dernière version de Zero (%1).")
                                .arg(QString::fromLatin1(APP_VERSION_STR)));
            btnCancel->setText(trText("OK", "موافق", "OK"));
            return;
        }

        if (err != QNetworkReply::NoError) {
            titleLbl->setText(trText("Update Check Failed", "تعذّر التحقق من التحديثات", "Échec de la vérification"));
            bodyLbl->setText(trText("Unable to connect to GitHub (%1).",
                                    "تعذّر الاتصال بـ GitHub (%1).",
                                    "Impossible de se connecter à GitHub (%1).").arg(errStr));
            btnReleases->setVisible(true);
            btnCancel->setText(trText("Close", "إغلاق", "Fermer"));
            return;
        }

        QJsonDocument doc = QJsonDocument::fromJson(payload);
        if (!doc.isObject()) {
            titleLbl->setText(trText("Up to Date", "محدّث", "À jour"));
            bodyLbl->setText(trText("No releases found yet on GitHub.",
                                    "لا توجد إصدارات منشورة بعد على GitHub.",
                                    "Aucune version publiée sur GitHub pour le moment."));
            btnCancel->setText(trText("OK", "موافق", "OK"));
            return;
        }

        QJsonObject obj = doc.object();
        const QString tag = obj.value(QStringLiteral("tag_name")).toString();
        const QString htmlUrl = obj.value(QStringLiteral("html_url")).toString();
        if (!htmlUrl.isEmpty()) releasePageUrl = htmlUrl;

        if (!isRemoteNewer(parseVersion(tag), parseVersion(QString::fromLatin1(APP_VERSION_STR)))) {
            titleLbl->setText(trText("Up to Date", "محدّث", "À jour"));
            bodyLbl->setText(trText("You are using the latest version of Zero (%1).",
                                    "أنت تستخدم أحدث إصدار من Zero (%1).",
                                    "Vous utilisez la dernière version de Zero (%1).")
                                .arg(QString::fromLatin1(APP_VERSION_STR)));
            btnCancel->setText(trText("OK", "موافق", "OK"));
            return;
        }

        QList<ReleaseAsset> assets;
        const QJsonArray arr = obj.value(QStringLiteral("assets")).toArray();
        for (const QJsonValue &v : arr) {
            if (!v.isObject()) continue;
            const QJsonObject ao = v.toObject();
            ReleaseAsset a;
            a.name = ao.value(QStringLiteral("name")).toString();
            a.downloadUrl = ao.value(QStringLiteral("browser_download_url")).toString();
            a.sha256 = normalizeSha256Hex(ao.value(QStringLiteral("digest")).toString());
            if (!a.name.isEmpty() && !a.downloadUrl.isEmpty()) {
                assets.push_back(a);
            }
        }

        chosenAsset = selectPlatformAsset(assets, runningAsAppImage, isInPlaceAppImage);
        if (!chosenAsset.name.isEmpty()) {
            const QString exactChk = chosenAsset.name + QStringLiteral(".sha256");
            for (const auto &a : assets) {
                if (a.name.compare(exactChk, Qt::CaseInsensitive) == 0) {
                    checksumAssetUrl = a.downloadUrl;
                    break;
                }
            }
            if (checksumAssetUrl.isEmpty()) {
                for (const auto &a : assets) {
                    if (a.name.endsWith(QStringLiteral(".sha256"), Qt::CaseInsensitive) ||
                        a.name.compare(QStringLiteral("SHA256SUMS.txt"), Qt::CaseInsensitive) == 0 ||
                        a.name.compare(QStringLiteral("checksums.txt"), Qt::CaseInsensitive) == 0) {
                        checksumAssetUrl = a.downloadUrl;
                        break;
                    }
                }
            }
        }

        titleLbl->setText(trText("Update Available", "يتوفر تحديث جديد", "Mise à jour disponible"));
        bodyLbl->setText(trText("A new version of Zero is available: %1",
                                "يتوفر إصدار جديد من Zero: %1",
                                "Une nouvelle version de Zero est disponible : %1").arg(tag));
        btnReleases->setVisible(true);
        btnCancel->setText(trText("Later", "لاحقاً", "Plus tard"));

        if (!chosenAsset.downloadUrl.isEmpty()) {
            btnPrimary->setText(isInPlaceAppImage
                ? trText("Update In-Place", "تحديث مباشر", "Mettre à jour")
                : trText("Download", "تنزيل", "Télécharger"));
            btnPrimary->setVisible(true);
            connect(btnPrimary, &QPushButton::clicked, &dlg, beginDownloadWithOptionalChecksum);
        }
    });

    dlg.exec();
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

        QAction *actEnd = menu.addAction(trText("&End Task\tDel", "إنهاء المهمة\tDel", "&Terminer la tâche\tDel"), this, &MainWindow::onEndTask);
        actEnd->setEnabled(hasProc);
        menu.addSeparator();
        QAction *actOpen = menu.addAction(trText("&Open File Location", "فتح موقع الملف", "&Ouvrir l'emplacement du fichier"), this, &MainWindow::onOpenProcessLocation);
        actOpen->setEnabled(hasPath);
        QAction *actProps = menu.addAction(trText("&Properties", "الخصائص", "&Propriétés"), this, &MainWindow::onShowProcessProperties);
        actProps->setEnabled(hasPath);
        QAction *actSearch = menu.addAction(trText("&Search Online", "البحث عبر الإنترنت", "&Rechercher en ligne"), this, &MainWindow::onSearchProcessOnline);
        actSearch->setEnabled(hasProc);
        menu.addSeparator();
        menu.addAction(trText("&Refresh\tCtrl+R", "تحديث\tCtrl+R", "&Actualiser\tCtrl+R"), this, &MainWindow::onRefresh);
    } else {
        bool hasApp = (sel >= 0 && sel < static_cast<int>(m_apps.size()));
        bool hasFolder = hasApp && !openFolderPathForApp(m_apps[sel]).isEmpty();

        QAction *actUninstall = menu.addAction(trText("&Uninstall...\tEnter", "إلغاء التثبيت...\tEnter", "&Désinstaller...\tEnter"), this, &MainWindow::onUninstallSelected);
        actUninstall->setEnabled(hasApp);
        QAction *actForce = menu.addAction(trText("&Force Removal...\tDel", "حذف قسري...\tDel", "&Suppression forcée...\tDel"), this, &MainWindow::onForceRemoveSelected);
        actForce->setEnabled(hasApp);
        QAction *actLeftovers = menu.addAction(trText("Scan &Leftovers...", "فحص البقايا...", "Analyser les &résidus..."), this, &MainWindow::onScanLeftoversSelected);
        actLeftovers->setEnabled(hasApp);
        menu.addSeparator();
        QAction *actFolder = menu.addAction(trText("&Installation Folder", "مجلد التثبيت", "&Dossier d'installation"), this, &MainWindow::onOpenAppFolder);
        actFolder->setEnabled(hasFolder);
        QAction *actSearch = menu.addAction(trText("&Search Online...", "البحث عبر الإنترنت...", "&Rechercher en ligne..."), this, &MainWindow::onSearchAppOnline);
        actSearch->setEnabled(hasApp);
        menu.addSeparator();
        menu.addAction(trText("&Refresh\tCtrl+R", "تحديث\tCtrl+R", "&Actualiser\tCtrl+R"), this, &MainWindow::onRefresh);
    }

    menu.exec(m_table->viewport()->mapToGlobal(pos));
}

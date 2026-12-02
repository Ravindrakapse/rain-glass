import AppKit
import ServiceManagement

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private var statusItem: NSStatusItem!
    private var core: RenderCore?
    private var overlays: [OverlayController] = []
    private var hotKey: HotKey?
    private var hotKeyFailed = false
    private let audio = RainAudio()
    private let settings = Settings.shared
    private(set) var active = false

    func applicationDidFinishLaunching(_ notification: Notification) {
        RGLog.write("launch \(Bundle.main.bundlePath) args=\(CommandLine.arguments.dropFirst()) preflight=\(CGPreflightScreenCaptureAccess())")
        do { core = try RenderCore() } catch {
            RGLog.write("RenderCore failed: \(error)")
            alert("Metal is not available", "\(error)")
            NSApp.terminate(nil)
            return
        }
        setupStatusItem()
        registerHotKey()

        NotificationCenter.default.addObserver(self, selector: #selector(settingsChanged), name: Settings.didChange, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(screensChanged),
                                               name: NSApplication.didChangeScreenParametersNotification, object: nil)
        NSWorkspace.shared.notificationCenter.addObserver(self, selector: #selector(willSleep),
                                                          name: NSWorkspace.willSleepNotification, object: nil)

        if !CGPreflightScreenCaptureAccess() {
            // Shows the system prompt once; the user then enables Rain Glass in System Settings.
            let ok = CGRequestScreenCaptureAccess()
            RGLog.write("requested screen capture access -> \(ok)")
        }
        if CommandLine.arguments.contains("--start") {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { self.activate() }
        }
    }

    // MARK: - Toggle

    @objc func toggle() {
        RGLog.write("toggle (active=\(active))")
        active ? deactivate() : activate()
    }

    func activate() {
        guard !active, let core else { RGLog.write("activate skipped (active=\(active), core=\(core != nil))"); return }
        // Don't trust the preflight alone (it can be stale); the capture itself is the real test.
        RGLog.write("activate: preflight=\(CGPreflightScreenCaptureAccess()) screens=\(NSScreen.screens.count)")
        active = true
        let screens = settings.allDisplays ? NSScreen.screens : [Self.laptopScreen()]
        let keep = statusItemWindowIDs()
        overlays = screens.map { OverlayController(screen: $0, core: core) }
        for o in overlays {
            o.onFailure = { [weak self] err in self?.captureFailed(err) }
            o.show(keepVisible: keep)
        }
        // Watchdog: if no screen frame arrives, say so instead of failing silently.
        let started = overlays
        DispatchQueue.main.asyncAfter(deadline: .now() + 5) { [weak self] in
            guard let self, self.active, started.first === self.overlays.first else { return }
            if !started.contains(where: { $0.hasFrames }) {
                RGLog.write("watchdog: no frames after 5 s (preflight=\(CGPreflightScreenCaptureAccess()))")
                self.deactivate()
                self.showPermissionHelp()
            }
        }
        if settings.sound { audio.start(intensity: settings.intensity, thunder: settings.thunder, volume: settings.volumeGain) }
        updateIcon()
    }

    /// The built-in display if there is one, otherwise the main display.
    static func laptopScreen() -> NSScreen {
        for s in NSScreen.screens {
            if let n = s.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber,
               CGDisplayIsBuiltin(n.uint32Value) != 0 { return s }
        }
        return NSScreen.main ?? NSScreen.screens[0]
    }

    func deactivate() {
        guard active else { return }
        RGLog.write("deactivate")
        active = false
        let closing = overlays
        overlays = []
        for o in closing { o.hide { _ = closing } }
        audio.stop()
        updateIcon()
    }

    private func captureFailed(_ error: Error) {
        RGLog.write("capture failed: \(error) (preflight=\(CGPreflightScreenCaptureAccess()))")
        guard active else { return }
        deactivate()
        let ns = error as NSError
        if !CGPreflightScreenCaptureAccess() || ns.code == -3801 /* userDeclined */ {
            showPermissionHelp()
        } else {
            alert("Rain Glass couldn't see the screen", error.localizedDescription)
        }
    }

    @objc private func settingsChanged() {
        overlays.forEach { $0.applySettings() }
        if active && settings.sound {
            audio.start(intensity: settings.intensity, thunder: settings.thunder, volume: settings.volumeGain)
        } else {
            audio.stop()
        }
        registerHotKey()
        rebuildMenu()
    }

    @objc private func screensChanged() {
        RGLog.write("screens changed (active=\(active))")
        guard active else { return }
        // Display arrangement changed: rebuild overlays for the new geometry.
        deactivate()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { self.activate() }
    }

    @objc private func willSleep() { if active { deactivate() } }

    // MARK: - Hotkey

    private func registerHotKey() {
        let p = hotKeyPresets[settings.hotkey]
        hotKey = nil
        hotKey = HotKey(keyCode: p.keyCode, modifiers: p.modifiers) { [weak self] in self?.toggle() }
        hotKeyFailed = hotKey == nil
        RGLog.write("hotkey \(p.title) registered=\(!hotKeyFailed)")
    }

    // MARK: - Menu bar

    private func setupStatusItem() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        updateIcon()
        let menu = NSMenu()
        menu.delegate = self
        statusItem.menu = menu
        rebuildMenu()
    }

    private func statusItemWindowIDs() -> [CGWindowID] {
        // On macOS 26 the menu-bar extra is hosted out of process and its window number
        // doesn't fit a CGWindowID; it isn't one of our captured windows then anyway.
        guard let n = statusItem.button?.window?.windowNumber, n > 0, n <= Int(UInt32.max) else { return [] }
        return [CGWindowID(n)]
    }

    private func updateIcon() {
        let name = active ? "cloud.rain.fill" : "cloud.rain"
        let img = NSImage(systemSymbolName: name, accessibilityDescription: "Rain Glass")
        img?.isTemplate = true
        statusItem.button?.image = img
    }

    func menuNeedsUpdate(_ menu: NSMenu) { rebuildMenu() }

    private func rebuildMenu() {
        guard let menu = statusItem?.menu else { return }
        menu.removeAllItems()
        let hk = hotKeyPresets[settings.hotkey].title.components(separatedBy: "  ").first ?? ""

        let toggleItem = NSMenuItem(title: active ? "Stop the Rain   \(hk)" : "Let It Rain   \(hk)", action: #selector(toggle), keyEquivalent: "")
        toggleItem.target = self
        menu.addItem(toggleItem)
        if hotKeyFailed {
            let w = NSMenuItem(title: "Hotkey \(hk) is taken by another app — pick another", action: nil, keyEquivalent: "")
            w.isEnabled = false
            menu.addItem(w)
        }
        menu.addItem(.separator())

        menu.addItem(submenu("Rain", ["Drizzle", "Rain", "Downpour"], selected: settings.intensity) { self.settings.intensity = $0 })
        menu.addItem(submenu("Glass Fog", ["Clear", "Light", "Medium", "Heavy"], selected: settings.fog) { self.settings.fog = $0 })

        let sound = NSMenu()
        sound.addItem(check("Rain Sound", settings.sound) { self.settings.sound.toggle() })
        sound.addItem(check("Distant Thunder", settings.thunder) { self.settings.thunder.toggle() })
        sound.addItem(.separator())
        for (i, t) in ["Quiet", "Medium", "Loud"].enumerated() {
            sound.addItem(check("Volume: \(t)", settings.volume == i) { self.settings.volume = i })
        }
        if let f = RainAudio.customRainFile {
            sound.addItem(.separator())
            let it = NSMenuItem(title: "Using \(f.lastPathComponent)", action: nil, keyEquivalent: "")
            it.isEnabled = false
            sound.addItem(it)
        }
        let soundItem = NSMenuItem(title: "Sound", action: nil, keyEquivalent: "")
        soundItem.submenu = sound
        menu.addItem(soundItem)

        menu.addItem(submenu("Performance", ["Cool — 30 fps (less heat)", "Smooth — 60 fps"], selected: settings.smooth ? 1 : 0) { self.settings.smooth = $0 == 1 })
        menu.addItem(submenu("Hotkey", hotKeyPresets.map { $0.title }, selected: settings.hotkey) { self.settings.hotkey = $0 })
        menu.addItem(check("Cover External Displays Too", settings.allDisplays) {
            self.settings.allDisplays.toggle()
            if self.active { self.deactivate(); DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { self.activate() } }
        })
        menu.addItem(check("Open at Login", SMAppService.mainApp.status == .enabled) {
            do {
                if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() }
                else { try SMAppService.mainApp.register() }
            } catch { self.alert("Couldn't change login item", error.localizedDescription) }
        })
        menu.addItem(.separator())
        let perm = NSMenuItem(title: "Screen Recording Settings…", action: #selector(openPrivacy), keyEquivalent: "")
        perm.target = self
        menu.addItem(perm)
        let quit = NSMenuItem(title: "Quit Rain Glass", action: #selector(quit), keyEquivalent: "q")
        quit.target = self
        menu.addItem(quit)
    }

    private func submenu(_ title: String, _ options: [String], selected: Int, _ pick: @escaping (Int) -> Void) -> NSMenuItem {
        let m = NSMenu()
        for (i, t) in options.enumerated() { m.addItem(check(t, i == selected) { pick(i) }) }
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        item.submenu = m
        return item
    }

    private func check(_ title: String, _ on: Bool, _ action: @escaping () -> Void) -> NSMenuItem {
        let item = ClosureMenuItem(title: title, handler: action)
        item.state = on ? .on : .off
        return item
    }

    @objc private func openPrivacy() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func quit() {
        deactivate()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { NSApp.terminate(nil) }
    }

    // MARK: - Alerts

    private func showPermissionHelp() {
        RGLog.write("showing permission help")
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = "Rain Glass needs Screen Recording access"
        a.informativeText = "To show your apps through the wet glass, Rain Glass has to see what is on screen (nothing is saved or sent anywhere).\n\nOpen System Settings → Privacy & Security → Screen & System Audio Recording, turn on Rain Glass, then quit and reopen Rain Glass."
        a.addButton(withTitle: "Open System Settings")
        a.addButton(withTitle: "Later")
        if a.runModal() == .alertFirstButtonReturn { openPrivacy() }
    }

    private func alert(_ title: String, _ text: String) {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = title
        a.informativeText = text
        a.runModal()
    }
}

/// NSMenuItem that runs a closure.
final class ClosureMenuItem: NSMenuItem {
    private let handler: () -> Void
    init(title: String, handler: @escaping () -> Void) {
        self.handler = handler
        super.init(title: title, action: #selector(fire), keyEquivalent: "")
        target = self
    }
    required init(coder: NSCoder) { fatalError("not used") }
    @objc private func fire() { handler() }
}

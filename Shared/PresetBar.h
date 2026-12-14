#pragma once

#include "CheckedStateProcessor.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace adi
{
// Tracks the active preset selection and clean baseline across editor close/reopen.
struct PresetSession
{
    juce::String name;
    juce::File file;
    juce::MemoryBlock baseline;
    bool initialized = false;

    bool isUser() const noexcept { return file != juce::File{}; }
    bool operator==(const PresetSession&) const = default;
};

// Records a preset session transition inside a juce::UndoManager transaction.
class PresetSessionUndoAction final : public juce::UndoableAction
{
public:
    PresetSessionUndoAction(PresetSession& target, PresetSession beforeState, PresetSession afterState)
        : session(target), before(std::move(beforeState)), after(std::move(afterState)) {}

    bool perform() override
    {
        session = after;
        return true;
    }

    bool undo() override
    {
        session = before;
        return true;
    }

    int getSizeInUnits() override { return 1; }

private:
    PresetSession& session;
    PresetSession before;
    PresetSession after;
};

struct FactoryPreset
{
    juce::String name;
    std::function<juce::MemoryBlock()> build;
};

struct PresetEntry
{
    juce::String name;
    juce::File file;
    std::function<juce::MemoryBlock()> build;

    bool isUser() const noexcept { return file != juce::File{}; }
};

// Plain-file preset storage in <Documents>/ADI/<pluginName>/Presets using the plug-in's own state bytes.
class PresetStore
{
public:
    static constexpr std::size_t defaultMaxFileBytes = 16u * 1024u * 1024u;
    static constexpr int maxNameLength = 96;

    static juce::String normalizedExtension(const juce::String& extension)
    {
        auto ext = extension.trim();
        if (ext.isEmpty())
            return ".adipreset";
        if (!ext.startsWithChar('.'))
            ext = "." + ext;
        return ext;
    }

    static bool isValidName(const juce::String& rawName)
    {
        const auto trimmed = rawName.trim();
        if (trimmed.isEmpty() || trimmed.length() > maxNameLength)
            return false;
        if (trimmed == "." || trimmed == ".." || trimmed.endsWithChar('.'))
            return false;
        for (int i = 0; i < trimmed.length(); ++i)
        {
            const auto ch = trimmed[i];
            if (ch < 0x20 || ch == 0x7f)
                return false;
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?'
                || ch == '"' || ch == '<' || ch == '>' || ch == '|')
                return false;
        }
        static constexpr std::array<const char*, 22> reservedWindowsNames {
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
        };
        const auto upper = trimmed.toUpperCase();
        for (const char* reserved : reservedWindowsNames)
            if (upper == reserved)
                return false;
        return true;
    }

    static juce::File defaultDirectory(const juce::String& pluginName)
    {
        if (!isValidName(pluginName))
            return {};
        return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
            .getChildFile("ADI")
            .getChildFile(pluginName.trim())
            .getChildFile("Presets");
    }

    static juce::File fileForName(const juce::File& directory,
                                  const juce::String& rawName,
                                  const juce::String& extension = ".adipreset")
    {
        if (directory == juce::File{} || !isValidName(rawName))
            return {};
        const auto cleanName = rawName.trim();
        const auto ext = normalizedExtension(extension);
        const auto candidate = directory.getChildFile(cleanName + ext);
        if (candidate.getParentDirectory() != directory
            || candidate.getFileNameWithoutExtension() != cleanName)
            return {};
        return candidate;
    }

    static juce::Result save(const juce::File& file,
                             const juce::MemoryBlock& data,
                             std::size_t maxBytes = defaultMaxFileBytes)
    {
        if (file == juce::File{})
            return juce::Result::fail("Invalid preset file path.");
        if (data.getSize() == 0)
            return juce::Result::fail("Preset state is empty.");
        if (data.getSize() > maxBytes)
            return juce::Result::fail("Preset state exceeds the maximum allowed size.");
        if (auto dirResult = file.getParentDirectory().createDirectory(); dirResult.failed())
            return dirResult;

        juce::TemporaryFile temporary(file);
        {
            auto stream = temporary.getFile().createOutputStream();
            if (!stream)
                return juce::Result::fail("Could not open temporary preset file for writing.");
            if (!stream->write(data.getData(), data.getSize()))
                return juce::Result::fail("Could not write preset data.");
            stream->flush();
            if (stream->getStatus().failed())
                return stream->getStatus();
        }
        if (!temporary.overwriteTargetFileWithTemporary())
            return juce::Result::fail("Could not replace preset file.");
        return juce::Result::ok();
    }

    static juce::Result load(const juce::File& file,
                             juce::MemoryBlock& out,
                             std::size_t maxBytes = defaultMaxFileBytes)
    {
        if (file == juce::File{} || !file.existsAsFile())
            return juce::Result::fail("Preset file does not exist.");
        const auto fileSize = file.getSize();
        if (fileSize <= 0 || static_cast<std::uint64_t>(fileSize) > maxBytes)
            return juce::Result::fail("Preset file is empty or exceeds the maximum allowed size.");
        juce::MemoryBlock loaded;
        if (!file.loadFileAsData(loaded) || loaded.getSize() == 0 || loaded.getSize() > maxBytes)
            return juce::Result::fail("Could not read preset file.");
        out = std::move(loaded);
        return juce::Result::ok();
    }

    static juce::Result remove(const juce::File& file, const juce::File& directory)
    {
        if (file == juce::File{} || directory == juce::File{})
            return juce::Result::fail("Invalid preset path.");
        if (!file.existsAsFile() || file.isSymbolicLink())
            return juce::Result::fail("Preset file cannot be removed.");
        if (file.getParentDirectory() != directory || !file.isAChildOf(directory))
            return juce::Result::fail("Refusing to remove a file outside the preset folder.");
        if (!file.deleteFile())
            return juce::Result::fail("Could not delete preset file.");
        return juce::Result::ok();
    }

    static std::vector<juce::File> list(const juce::File& directory,
                                        const juce::String& extension = ".adipreset")
    {
        std::vector<juce::File> result;
        if (directory == juce::File{} || !directory.isDirectory())
            return result;
        const auto ext = normalizedExtension(extension);
        const auto found = directory.findChildFiles(juce::File::findFiles, false, "*" + ext);
        result.reserve(static_cast<std::size_t>(found.size()));
        for (const auto& candidate : found)
        {
            if (candidate.getParentDirectory() == directory
                && candidate.hasFileExtension(ext)
                && isValidName(candidate.getFileNameWithoutExtension()))
                result.push_back(candidate);
        }
        std::sort(result.begin(), result.end(), [](const juce::File& a, const juce::File& b)
        {
            return a.getFileNameWithoutExtension().compareNatural(b.getFileNameWithoutExtension()) < 0;
        });
        return result;
    }
};

// Shared top-bar preset browser that inherits the host plug-in's LookAndFeel.
class PresetBar : public juce::Component
{
public:
    struct Config
    {
        juce::String pluginName;
        juce::File directory;
        juce::String extension { ".adipreset" };
        std::size_t maxFileBytes { PresetStore::defaultMaxFileBytes };
        PresetSession* session = nullptr;
        std::vector<FactoryPreset> factoryPresets;
        std::function<juce::MemoryBlock()> captureState;
        std::function<bool(const juce::MemoryBlock&)> applyState;
        std::function<bool(const juce::MemoryBlock&, const juce::MemoryBlock&)> statesEqual;
        std::function<std::uint64_t()> stateRevision;
        // When provided, applyState and session must outlive undoManager.
        juce::UndoManager* undoManager = nullptr;

        static Config forProcessor(CheckedStateProcessor& processor,
                                   PresetSession& targetSession,
                                   juce::UndoManager* undo = nullptr,
                                   std::vector<FactoryPreset> factories = {},
                                   juce::File directoryOverride = {})
        {
            Config c;
            c.pluginName = processor.getName();
            c.directory = directoryOverride != juce::File{}
                ? std::move(directoryOverride)
                : PresetStore::defaultDirectory(c.pluginName);
            c.session = &targetSession;
            c.factoryPresets = std::move(factories);
            c.captureState = [&processor]
            {
                juce::MemoryBlock bytes;
                processor.getStateInformation(bytes);
                return bytes;
            };
            c.applyState = [&processor](const juce::MemoryBlock& bytes)
            {
                return processor.restoreState(bytes.getData(), static_cast<int>(bytes.getSize()));
            };
            c.undoManager = undo;
            return c;
        }
    };

    PresetBar()
    {
        prevButton.setButtonText("<");
        prevButton.setTooltip("Previous preset");
        prevButton.setConnectedEdges(juce::Button::ConnectedOnRight);
        prevButton.onClick = [this] { stepPrevious(); };

        nameButton.setTooltip("Presets");
        nameButton.setConnectedEdges(juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
        nameButton.onClick = [this] { showMenu(); };

        nextButton.setButtonText(">");
        nextButton.setTooltip("Next preset");
        nextButton.setConnectedEdges(juce::Button::ConnectedOnLeft);
        nextButton.onClick = [this] { stepNext(); };

        addAndMakeVisible(prevButton);
        addAndMakeVisible(nameButton);
        addAndMakeVisible(nextButton);
        updateButtons();
    }

    void configure(Config nextConfig)
    {
        cfg = std::move(nextConfig);
        cfg.extension = PresetStore::normalizedExtension(cfg.extension);
        if (cfg.directory == juce::File{} && cfg.pluginName.isNotEmpty())
            cfg.directory = PresetStore::defaultDirectory(cfg.pluginName);
        hasLastRevision = false;
        refresh();
        sync(true);
    }

    void resized() override
    {
        auto area = getLocalBounds();
        const int arrowWidth = std::clamp(area.getHeight(), 22, 28);
        if (area.getWidth() < arrowWidth * 2 + 40)
        {
            prevButton.setBounds({});
            nextButton.setBounds({});
            nameButton.setBounds(area);
            return;
        }
        prevButton.setBounds(area.removeFromLeft(arrowWidth));
        nextButton.setBounds(area.removeFromRight(arrowWidth));
        nameButton.setBounds(area);
    }

    void refresh()
    {
        items.clear();
        items.reserve(cfg.factoryPresets.size() + 16u);
        for (const auto& factory : cfg.factoryPresets)
            items.push_back({ factory.name, {}, factory.build });
        for (const auto& file : PresetStore::list(cfg.directory, cfg.extension))
            items.push_back({ file.getFileNameWithoutExtension(), file, {} });

        reconcileSelection();
        updateButtons();
    }

    void sync(bool force = false)
    {
        if (!cfg.captureState)
        {
            updateButtons();
            return;
        }

        auto& session = currentSession();
        const bool hasRevision = static_cast<bool>(cfg.stateRevision);
        const std::uint64_t revision = hasRevision ? cfg.stateRevision() : 0u;
        const bool sessionChanged = session.initialized != lastSyncedInitialized
            || session.name != lastSyncedName
            || session.file != lastSyncedFile;

        if (!force && hasRevision && hasLastRevision && revision == lastRevision && !sessionChanged)
            return;

        const auto current = captureCurrentState();
        if (!session.initialized)
        {
            activeIdx = findMatchingEntry(current);
            if (activeIdx >= 0)
            {
                const auto& matched = items[static_cast<std::size_t>(activeIdx)];
                session.name = matched.name;
                session.file = matched.file;
            }
            else
            {
                session.name = "Custom";
                session.file = juce::File{};
            }
            session.baseline = current;
            session.initialized = true;
            dirty = false;
        }
        else
        {
            reconcileSelection();
            if (session.isUser() && activeIdx < 0)
            {
                session.file = juce::File{};
                session.baseline.reset();
            }
            dirty = session.baseline.getSize() == 0 || !statesMatch(current, session.baseline);
        }

        lastRevision = revision;
        hasLastRevision = hasRevision;
        lastSyncedInitialized = session.initialized;
        lastSyncedName = session.name;
        lastSyncedFile = session.file;
        updateButtons();
    }

    int presetCount() const noexcept { return static_cast<int>(items.size()); }
    const std::vector<PresetEntry>& entries() const noexcept { return items; }
    int activeIndex() const noexcept { return activeIdx; }
    juce::String activeName() const { return currentSession().name; }

    bool activeIsUser() const noexcept
    {
        if (activeIdx < 0 || static_cast<std::size_t>(activeIdx) >= items.size())
            return false;
        const auto& entry = items[static_cast<std::size_t>(activeIdx)];
        return entry.isUser() && currentSession().isUser() && entry.file == currentSession().file;
    }

    bool isDirty() const noexcept { return dirty; }

    juce::String displayText() const
    {
        const auto label = currentSession().name.isNotEmpty() ? currentSession().name : juce::String("Custom");
        return dirty ? (label + " *") : label;
    }

    bool loadPreset(int index)
    {
        if (index < 0 || static_cast<std::size_t>(index) >= items.size() || !cfg.applyState || !cfg.captureState)
            return false;

        const auto entry = items[static_cast<std::size_t>(index)];
        juce::MemoryBlock bytes;
        if (entry.isUser())
        {
            if (PresetStore::load(entry.file, bytes, cfg.maxFileBytes).failed())
                return false;
        }
        else
        {
            if (!entry.build)
                return false;
            bytes = entry.build();
            if (bytes.getSize() == 0)
                return false;
        }

        const auto beforeSession = currentSession();
        const auto beforeState = cfg.undoManager != nullptr ? captureCurrentState() : juce::MemoryBlock{};
        if (cfg.undoManager != nullptr)
            cfg.undoManager->beginNewTransaction("Load preset");

        // Apply state before mutating currentSession so custom undo stacks capture the prior session.
        if (!cfg.applyState(bytes))
            return false;

        const auto afterState = captureCurrentState();
        PresetSession afterSession { entry.name, entry.file, afterState, true };
        if (cfg.undoManager != nullptr)
        {
            cfg.undoManager->perform(new PresetLoadUndoAction(
                cfg.applyState, currentSession(), beforeState, afterState, beforeSession, afterSession));
        }
        else
        {
            currentSession() = std::move(afterSession);
        }

        activeIdx = index;
        dirty = false;
        recordSyncedState();
        updateButtons();
        return true;
    }

    bool stepPrevious() { return stepBy(-1); }

    bool stepNext() { return stepBy(1); }

    juce::Result saveCurrent()
    {
        if (!activeIsUser())
            return juce::Result::fail("Only user presets can be overwritten with Save.");
        if (!cfg.captureState)
            return juce::Result::fail("State capture is unavailable.");

        auto& session = currentSession();
        if (session.file.getParentDirectory() != cfg.directory)
            return juce::Result::fail("Refusing to overwrite a file outside the preset folder.");

        const auto bytes = captureCurrentState();
        if (auto result = PresetStore::save(session.file, bytes, cfg.maxFileBytes); result.failed())
            return result;

        session.baseline = bytes;
        session.initialized = true;
        dirty = false;
        recordSyncedState();
        updateButtons();
        return juce::Result::ok();
    }

    juce::Result saveAs(const juce::String& rawName)
    {
        if (!PresetStore::isValidName(rawName))
            return juce::Result::fail("Enter a valid preset name.");
        if (!cfg.captureState)
            return juce::Result::fail("State capture is unavailable.");

        const auto cleanName = rawName.trim();
        const auto target = PresetStore::fileForName(cfg.directory, cleanName, cfg.extension);
        if (target == juce::File{})
            return juce::Result::fail("Could not build a preset file path for this name.");

        const auto bytes = captureCurrentState();
        if (auto result = PresetStore::save(target, bytes, cfg.maxFileBytes); result.failed())
            return result;

        currentSession() = PresetSession { cleanName, target, bytes, true };
        refresh();
        dirty = false;
        recordSyncedState();
        updateButtons();
        return juce::Result::ok();
    }

    juce::Result deleteActive()
    {
        if (!activeIsUser())
            return juce::Result::fail("Only user presets can be deleted.");

        const auto target = currentSession().file;
        if (auto result = PresetStore::remove(target, cfg.directory); result.failed())
            return result;

        // Keep the live plug-in state untouched; mark it as unsaved custom state.
        currentSession() = PresetSession { "Custom", {}, {}, true };
        refresh();
        activeIdx = -1;
        dirty = true;
        recordSyncedState();
        updateButtons();
        return juce::Result::ok();
    }

    juce::PopupMenu buildMenu() const
    {
        juce::PopupMenu menu;
        bool hasFactory = false;
        bool hasUser = false;
        for (const auto& entry : items)
        {
            if (entry.isUser())
                hasUser = true;
            else
                hasFactory = true;
        }

        if (hasFactory)
        {
            if (hasUser)
                menu.addSectionHeader("Factory");
            for (std::size_t i = 0; i < items.size(); ++i)
                if (!items[i].isUser())
                    menu.addItem(presetIdBase + static_cast<int>(i), items[i].name, true,
                                 static_cast<int>(i) == activeIdx);
        }

        if (hasUser)
        {
            if (hasFactory)
                menu.addSeparator();
            menu.addSectionHeader("User");
            for (std::size_t i = 0; i < items.size(); ++i)
                if (items[i].isUser())
                    menu.addItem(presetIdBase + static_cast<int>(i), items[i].name, true,
                                 static_cast<int>(i) == activeIdx);
        }

        if (!items.empty())
            menu.addSeparator();

        const bool userActive = activeIsUser();
        menu.addItem(saveMenuId, "Save", userActive);
        menu.addItem(saveAsMenuId, "Save As...", true);
        menu.addItem(deleteMenuId, "Delete", userActive);
        return menu;
    }

    void showMenu()
    {
        refresh();
        sync();
        auto menu = buildMenu();
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&nameButton),
                           [self = juce::Component::SafePointer<PresetBar>(this)](int choice)
                           {
                               if (!self || choice == 0)
                                   return;
                               if (choice >= presetIdBase)
                               {
                                   const int idx = choice - presetIdBase;
                                   if (!self->loadPreset(idx))
                                       juce::AlertWindow::showMessageBoxAsync(
                                           juce::MessageBoxIconType::WarningIcon,
                                           "Load preset",
                                           "This preset could not be loaded.");
                                   return;
                               }
                               if (choice == saveMenuId)
                               {
                                   if (auto r = self->saveCurrent(); r.failed())
                                       juce::AlertWindow::showMessageBoxAsync(
                                           juce::MessageBoxIconType::WarningIcon,
                                           "Save preset",
                                           r.getErrorMessage());
                                   return;
                               }
                               if (choice == saveAsMenuId)
                               {
                                   self->promptSaveAs();
                                   return;
                               }
                               if (choice == deleteMenuId)
                               {
                                   self->promptDeleteActive();
                                   return;
                               }
                           });
    }

private:
    static constexpr int saveMenuId = 1;
    static constexpr int saveAsMenuId = 2;
    static constexpr int deleteMenuId = 3;
    static constexpr int presetIdBase = 1000;

    class PresetLoadUndoAction final : public juce::UndoableAction
    {
    public:
        PresetLoadUndoAction(std::function<bool(const juce::MemoryBlock&)> apply,
                             PresetSession& targetSession,
                             juce::MemoryBlock beforeStateBytes,
                             juce::MemoryBlock afterStateBytes,
                             PresetSession beforeSessionState,
                             PresetSession afterSessionState)
            : applyFn(std::move(apply)),
              session(targetSession),
              beforeState(std::move(beforeStateBytes)),
              afterState(std::move(afterStateBytes)),
              beforeSession(std::move(beforeSessionState)),
              afterSession(std::move(afterSessionState)) {}

        bool perform() override
        {
            if (skipFirstPerform)
            {
                skipFirstPerform = false;
                session = afterSession;
                return true;
            }
            if (!applyFn || !applyFn(afterState))
                return false;
            session = afterSession;
            return true;
        }

        bool undo() override
        {
            if (!applyFn || !applyFn(beforeState))
                return false;
            session = beforeSession;
            return true;
        }

        int getSizeInUnits() override { return 1; }

    private:
        std::function<bool(const juce::MemoryBlock&)> applyFn;
        PresetSession& session;
        juce::MemoryBlock beforeState;
        juce::MemoryBlock afterState;
        PresetSession beforeSession;
        PresetSession afterSession;
        bool skipFirstPerform = true;
    };

    PresetSession& currentSession() noexcept { return cfg.session != nullptr ? *cfg.session : ownedSession; }
    const PresetSession& currentSession() const noexcept { return cfg.session != nullptr ? *cfg.session : ownedSession; }

    juce::MemoryBlock captureCurrentState() const
    {
        return cfg.captureState ? cfg.captureState() : juce::MemoryBlock{};
    }

    bool statesMatch(const juce::MemoryBlock& a, const juce::MemoryBlock& b) const
    {
        return cfg.statesEqual ? cfg.statesEqual(a, b) : (a == b);
    }

    int findMatchingEntry(const juce::MemoryBlock& current) const
    {
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            const auto& entry = items[i];
            juce::MemoryBlock candidate;
            if (entry.isUser())
            {
                if (PresetStore::load(entry.file, candidate, cfg.maxFileBytes).failed())
                    continue;
            }
            else if (entry.build)
            {
                candidate = entry.build();
            }
            if (candidate.getSize() > 0 && statesMatch(current, candidate))
                return static_cast<int>(i);
        }
        return -1;
    }

    void reconcileSelection()
    {
        const auto& session = currentSession();
        activeIdx = -1;
        if (!session.initialized)
            return;
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            const auto& entry = items[i];
            if (session.isUser())
            {
                if (entry.isUser() && entry.file == session.file)
                {
                    activeIdx = static_cast<int>(i);
                    return;
                }
            }
            else if (!entry.isUser() && entry.name == session.name)
            {
                activeIdx = static_cast<int>(i);
                return;
            }
        }
    }

    void recordSyncedState()
    {
        const auto& session = currentSession();
        hasLastRevision = static_cast<bool>(cfg.stateRevision);
        lastRevision = hasLastRevision ? cfg.stateRevision() : 0u;
        lastSyncedInitialized = session.initialized;
        lastSyncedName = session.name;
        lastSyncedFile = session.file;
    }

    bool stepBy(int delta)
    {
        refresh();
        const int count = static_cast<int>(items.size());
        if (count == 0)
            return false;
        const bool hasActive = activeIdx >= 0 && activeIdx < count;
        const int limit = hasActive ? (count - 1) : count;
        int index = hasActive
            ? ((activeIdx + delta + count) % count)
            : (delta > 0 ? 0 : count - 1);
        for (int attempt = 0; attempt < limit; ++attempt)
        {
            if (loadPreset(index))
                return true;
            index = (index + delta + count) % count;
        }
        return false;
    }

    void updateButtons()
    {
        nameButton.setButtonText(displayText());
        const bool canStep = static_cast<bool>(cfg.applyState) && static_cast<bool>(cfg.captureState)
            && (!items.empty() || cfg.directory != juce::File{});
        prevButton.setEnabled(canStep);
        nextButton.setEnabled(canStep);
    }

    void promptSaveAs()
    {
        auto window = std::make_unique<juce::AlertWindow>(
            "Save preset as", "Enter a preset name.", juce::MessageBoxIconType::NoIcon, this);
        window->addTextEditor("name", activeIsUser() ? activeName() : juce::String{}, "Name");
        window->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        window->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        auto* dialog = window.release();
        dialog->enterModalState(
            true,
            juce::ModalCallbackFunction::create(
                [self = juce::Component::SafePointer<PresetBar>(this),
                 dialogPtr = juce::Component::SafePointer<juce::AlertWindow>(dialog)](int answer)
                {
                    if (!self || !dialogPtr || answer == 0)
                        return;
                    const auto entered = dialogPtr->getTextEditorContents("name").trim();
                    if (!PresetStore::isValidName(entered))
                    {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::MessageBoxIconType::WarningIcon,
                            "Save preset as",
                            "Enter a valid preset name without path characters.");
                        return;
                    }
                    const auto target = PresetStore::fileForName(self->cfg.directory, entered, self->cfg.extension);
                    auto commit = [self, entered]
                    {
                        if (!self)
                            return;
                        if (auto r = self->saveAs(entered); r.failed())
                            juce::AlertWindow::showMessageBoxAsync(
                                juce::MessageBoxIconType::WarningIcon,
                                "Save preset as",
                                r.getErrorMessage());
                    };
                    if (target.existsAsFile())
                    {
                        juce::AlertWindow::showAsync(
                            juce::MessageBoxOptions{}
                                .withIconType(juce::MessageBoxIconType::QuestionIcon)
                                .withTitle("Overwrite preset")
                                .withMessage("Replace existing preset \"" + entered + "\"?")
                                .withButton("Replace", 1)
                                .withButton("Cancel", 0)
                                .withAssociatedComponent(self.getComponent()),
                            [commit = std::move(commit)](int confirm)
                            {
                                if (confirm != 0)
                                    commit();
                            });
                        return;
                    }
                    commit();
                }),
            true);
    }

    void promptDeleteActive()
    {
        if (!activeIsUser())
            return;
        const auto name = activeName();
        const auto expectedFile = currentSession().file;
        juce::AlertWindow::showAsync(
            juce::MessageBoxOptions{}
                .withIconType(juce::MessageBoxIconType::QuestionIcon)
                .withTitle("Delete preset")
                .withMessage("Delete \"" + name + "\"?")
                .withButton("Delete", 1)
                .withButton("Cancel", 0)
                .withAssociatedComponent(this),
            [self = juce::Component::SafePointer<PresetBar>(this), expectedFile](int confirm)
            {
                if (!self || confirm == 0)
                    return;
                if (!self->activeIsUser() || self->currentSession().file != expectedFile)
                    return;
                if (auto r = self->deleteActive(); r.failed())
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::WarningIcon,
                        "Delete preset",
                        r.getErrorMessage());
            });
    }

    Config cfg;
    PresetSession ownedSession;
    std::vector<PresetEntry> items;
    int activeIdx = -1;
    bool dirty = false;
    bool hasLastRevision = false;
    std::uint64_t lastRevision = 0u;
    bool lastSyncedInitialized = false;
    juce::String lastSyncedName;
    juce::File lastSyncedFile;
    juce::TextButton prevButton;
    juce::TextButton nameButton;
    juce::TextButton nextButton;
};
}

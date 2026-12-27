// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Screen reader helpers for the player.

#include "SonoAccessibility.h"
#include <iostream>
#include <typeinfo>

#if JUCE_WINDOWS
// Implemented in SonoAccessibilityWindows.cpp (kept apart so <windows.h> doesn't meet JUCE headers)
namespace SonoAccessibilityWindows
{
    bool isAvailable();
    bool raiseNotification (void* nativeHandle, const wchar_t* text, int priority);
}
#endif

namespace SonoAccessibility
{

//==============================================================================
void scrollIntoView (Component* comp)
{
    if (comp == nullptr)
        return;

    // A control in a section that is folded shut (the effects windows): open the section, or the screen reader is
    // told only about the empty space around it.
    if (auto* sections = comp->findParentComponentOfClass<ConcertinaPanel>())
        for (int i = 0; i < sections->getNumPanels(); ++i)
            if (auto* panel = sections->getPanel (i); panel != nullptr && panel->isParentOf (comp)
                && panel->getLocalArea (comp, comp->getLocalBounds()).getBottom() > panel->getHeight())
                sections->expandPanelFully (panel, false);

    for (auto* viewport = comp->findParentComponentOfClass<Viewport>();
         viewport != nullptr;
         viewport = viewport->findParentComponentOfClass<Viewport>())
    {
        auto* viewed = viewport->getViewedComponent();

        if (viewed == nullptr || ! (viewed == comp || viewed->isParentOf (comp)))
            continue;

        const auto target = viewed->getLocalArea (comp, comp->getLocalBounds());
        const auto view   = viewport->getViewArea();

        auto x = view.getX();
        auto y = view.getY();

        if (target.getRight() > view.getRight())    x = target.getRight() - view.getWidth();
        if (target.getX() < x)                      x = target.getX();
        if (target.getBottom() > view.getBottom())  y = target.getBottom() - view.getHeight();
        if (target.getY() < y)                      y = target.getY();

        if (x != view.getX() || y != view.getY())
            viewport->setViewPosition (x, y);
    }
}

//==============================================================================
// The text box inside a slider or an editable choice is a Label that opens a TextEditor
// when it gets focus. That editor has no name of its own, so give it the name of the
// control around it ("Out Level value", "Your instrument") before it is focused.
void nameLabelEditor (Component* comp)
{
    auto* label = dynamic_cast<Label*> (comp);
    if (label == nullptr || label->getProperties().contains ("sonoA11yNamed"))
        return;

    String name;
    if (auto* slider = dynamic_cast<Slider*> (label->getParentComponent()))
        name = (slider->getTitle().isNotEmpty() ? slider->getTitle() : slider->getName()) + " " + TRANS("value");
    else if (auto* combo = dynamic_cast<ComboBox*> (label->getParentComponent()))
        name = combo->getTitle().isNotEmpty() ? combo->getTitle() : combo->getName();
    else
        name = label->getTitle();

    if (name.trim().isEmpty())
        return;

    label->getProperties().set ("sonoA11yNamed", true);
    if (label->getTitle().isEmpty())
        label->setTitle (name);

    auto previous = label->onEditorShow;
    Component::SafePointer<Label> safe (label);
    label->onEditorShow = [safe, name, previous]
    {
        if (previous) previous();
        if (safe != nullptr)
            if (auto* editor = safe->getCurrentTextEditor())
                if (editor->getTitle().isEmpty())
                    editor->setTitle (name);
    };
}

KeyListener& spacePressesButton()
{
    struct SpaceKey : public KeyListener
    {
        bool keyPressed (const KeyPress& key, Component* origin) override
        {
            if (key.isKeyCode (KeyPress::spaceKey) && ! key.getModifiers().isAnyModifierKeyDown())
                if (auto* button = dynamic_cast<Button*> (origin))
                {
                    button->triggerClick();
                    return true;
                }
            return false;
        }
    };
    static SpaceKey listener;
    return listener;
}

// A slider's value box: the slider is already the Tab stop and says its value, and the box itself is reported
// only as the window around it (the host's window, in a plugin), so Tab steps over it. It still opens with a double-click.
static bool isSliderValueBox (Component* c)
{
    return dynamic_cast<Label*> (c) != nullptr && dynamic_cast<Slider*> (c->getParentComponent()) != nullptr;
}

// Steps over components marked with noTabStopProperty, over controls of zero size (laid out for another view:
// they cannot be seen or clicked) and over scroll areas (the controls inside are the stops, scrolled into view
// as they get focus); a screen reader would only name the window around them.
static bool isNoTabStop (Component* c)
{
    return c != nullptr && (c->getProperties().contains (noTabStopProperty) || c->getWidth() <= 0 || c->getHeight() <= 0
                            || dynamic_cast<Viewport*> (c) != nullptr || isSliderValueBox (c));
}

// Tab stays inside an open pop-up (the controls of the window behind it do nothing until it is closed): the next
// or previous stop in the pop-up, round from the last to the first. nullptr when current is not in a pop-up.
static Component* nextInPopup (Component* current, int step)
{
    auto* box = current != nullptr ? current->findParentComponentOfClass<CallOutBox>() : nullptr;
    if (box == nullptr)
        return nullptr;

    auto stops = KeyboardFocusTraverser().getAllComponents (box);
    stops.erase (std::remove_if (stops.begin(), stops.end(), [] (Component* c) { return isNoTabStop (c); }), stops.end());
    if (stops.empty())
        return nullptr;

    const auto it = std::find (stops.begin(), stops.end(), current);
    const int n = (int) stops.size();
    if (it == stops.end())
        return step > 0 ? stops.front() : stops.back();
    return stops[(size_t) (((int) (it - stops.begin()) + step + n) % n)];
}

Component* ScrollingKeyboardFocusTraverser::getNextComponent (Component* current)
{
    if (auto* inPopup = nextInPopup (current, 1))
    {
        nameLabelEditor (inPopup);
        scrollIntoView (inPopup);
        return inPopup;
    }

    auto* next = KeyboardFocusTraverser::getNextComponent (current);
    for (int guard = 0; isNoTabStop (next) && guard < 64; ++guard)
        next = KeyboardFocusTraverser::getNextComponent (next);
    nameLabelEditor (next);
    scrollIntoView (next);
    return next;
}

Component* ScrollingKeyboardFocusTraverser::getPreviousComponent (Component* current)
{
    if (auto* inPopup = nextInPopup (current, -1))
    {
        nameLabelEditor (inPopup);
        scrollIntoView (inPopup);
        return inPopup;
    }

    auto* prev = KeyboardFocusTraverser::getPreviousComponent (current);
    for (int guard = 0; isNoTabStop (prev) && guard < 64; ++guard)
        prev = KeyboardFocusTraverser::getPreviousComponent (prev);
    nameLabelEditor (prev);
    scrollIntoView (prev);
    return prev;
}

std::vector<Component*> ScrollingKeyboardFocusTraverser::getAllComponents (Component* parentComponent)
{
    auto all = KeyboardFocusTraverser::getAllComponents (parentComponent);
    all.erase (std::remove_if (all.begin(), all.end(), [] (Component* c) { return isNoTabStop (c); }), all.end());
    return all;
}

Component* ScrollingKeyboardFocusTraverser::getDefaultComponent (Component* parentComponent)
{
    auto* comp = KeyboardFocusTraverser::getDefaultComponent (parentComponent);
    nameLabelEditor (comp);
    scrollIntoView (comp);
    return comp;
}

//==============================================================================
namespace
{
    struct FocusScroller : public FocusChangeListener,
                           public DeletedAtShutdown
    {
        FocusScroller()             { Desktop::getInstance().addFocusChangeListener (this); }
        ~FocusScroller() override   { Desktop::getInstance().removeFocusChangeListener (this); clearSingletonInstance(); }

        void globalFocusChanged (Component* focused) override
        {
            scrollIntoView (focused);

            // Test aid: SB_FOCUS_LOG=1 prints what gets keyboard focus and what a screen reader would call it
            static const bool logFocus = SystemStats::getEnvironmentVariable ("SB_FOCUS_LOG", {}).isNotEmpty();
            if (logFocus && focused != nullptr)
            {
                String spoken, role;
                if (auto* h = focused->getAccessibilityHandler())
                {
                    spoken = h->getTitle();
                    if (auto* v = h->getValueInterface()) spoken << " = " << v->getCurrentValueAsString();
                    role = String ((int) h->getRole());
                }
                // the surrounding boxes a screen reader still sees, and their names
                String context;
                for (auto* a = focused->getParentComponent(); a != nullptr; a = a->getParentComponent())
                    if (auto* ah = a->getAccessibilityHandler())
                        if (! ah->isIgnored())
                            context << " < " << String ((int) ah->getRole()) << "'" << ah->getTitle() << "'";
                std::cout << "CONTEXT [" << spoken << "]" << context << std::endl;
                auto* p = focused->getParentComponent();
                std::cout << "FOCUS role " << role << " [" << spoken << "] " << typeid (*focused).name()
                          << " in " << (p ? String (typeid (*p).name()) + " '" + p->getTitle() + "' " + p->getName() : String())
                          << (dynamic_cast<Label*> (p) != nullptr ? " text '" + dynamic_cast<Label*> (p)->getText() + "'" : String())
                          << (p && p->getParentComponent() ? " < " + String (typeid (*p->getParentComponent()).name()) + " '" + p->getParentComponent()->getTitle() + "'" : String())
                          << std::endl;
            }
        }

        JUCE_DECLARE_SINGLETON (FocusScroller, false)
    };

    JUCE_IMPLEMENT_SINGLETON (FocusScroller)

    String spokenNameOf (Component* c)
    {
        if (c == nullptr)
            return {};

        if (c->getTitle().isNotEmpty())
            return c->getTitle();

        if (auto* b = dynamic_cast<Button*> (c))
            return b->getButtonText();

        return {};
    }

    template <typename Fn>
    void forEachDescendant (Component& parent, Fn&& fn)
    {
        for (auto* child : parent.getChildren())
        {
            fn (child);

            // Don't dig into the internals of compound widgets
            if (dynamic_cast<ComboBox*> (child) == nullptr && dynamic_cast<ListBox*> (child) == nullptr)
                forEachDescendant (*child, fn);
        }
    }

    Component* findFocusableByName (Component& parent, const String& name)
    {
        Component* found = nullptr;

        forEachDescendant (parent, [&] (Component* c)
        {
            if (found == nullptr && c->isShowing() && c->getWantsKeyboardFocus() && spokenNameOf (c) == name)
                found = c;
        });

        return found;
    }

    String nameFromLabelText (const String& labelText)
    {
        auto name = labelText.trim();

        // Give the bare "Output:" / "Input:" / "Device:" labels a clearer spoken name
        if (name == TRANS ("Output:"))  return TRANS ("Output device");
        if (name == TRANS ("Input:"))   return TRANS ("Input device");
        if (name == TRANS ("Device:"))  return TRANS ("Audio device");

        if (name.endsWithChar (':'))
            name = name.dropLastCharacters (1).trimEnd();

        return name;
    }

    struct FocusReturner : public ComponentListener
    {
        FocusReturner (Component& popup, Component& returnTo) : target (&returnTo)
        {
            popup.addComponentListener (this);
        }

        void componentBeingDeleted (Component& popup) override
        {
            popup.removeComponentListener (this);

            MessageManager::callAsync ([t = target]
            {
                if (t == nullptr || ! t->isShowing())
                    return;

                auto* focused = Component::getCurrentlyFocusedComponent();

                if (focused == nullptr || ! focused->isShowing() || focused->isParentOf (t))
                {
                    scrollIntoView (t.getComponent());
                    t->grabKeyboardFocus();
                }
            });

            delete this;
        }

        Component::SafePointer<Component> target;
    };
}

void installFocusScroller()
{
    FocusScroller::getInstance();
}

// One switch for every spoken announcement
static constexpr bool announcementsEnabled = true;

void announce (const String& message, AccessibilityHandler::AnnouncementPriority priority)
{
    if (! announcementsEnabled || message.isEmpty())
        return;

   #if JUCE_WINDOWS
    // A UI Automation notification, which screen readers speak in their own voice. It has to
    // come from an accessible element: the focused control, or the app's main window.
    if (SonoAccessibilityWindows::isAvailable())
    {
        Component* source = Component::getCurrentlyFocusedComponent();

        if (source == nullptr || ! source->isShowing())
            source = TopLevelWindow::getActiveTopLevelWindow();

        for (auto* c = source; c != nullptr; c = c->getParentComponent())
        {
            auto* handler = c->getAccessibilityHandler();

            if (handler != nullptr && ! handler->isIgnored())
            {
                const int level = priority == AccessibilityHandler::AnnouncementPriority::high   ? 2
                                : priority == AccessibilityHandler::AnnouncementPriority::medium ? 1 : 0;

                if (SonoAccessibilityWindows::raiseNotification (static_cast<void*> (handler->getNativeImplementation()),
                                                                 message.toWideCharPointer(), level))
                    return;
            }
        }

        // No accessible element to speak from: say nothing rather than use another voice.
        return;
    }
   #endif

    // macOS (VoiceOver), iOS, Android, and Windows older than 10 version 1709
    AccessibilityHandler::postAnnouncement (message, priority);
}

void returnFocusWhenClosed (Component& popup, Component& returnTo)
{
    new FocusReturner (popup, returnTo); // deletes itself when popup is deleted
}

//==============================================================================
SpeakingListBox::SpeakingListBox (const String& componentName, const String& emptyMsg)
    : ListBox (componentName), emptyMessage (emptyMsg)
{
}

void SpeakingListBox::focusGained (FocusChangeType cause)
{
    ListBox::focusGained (cause);

    if (auto* model = getListBoxModel())
    {
        const auto numRows = model->getNumRows();

        if (numRows > 0 && getSelectedRow() < 0)
            selectRow (0); // selection only; Enter is what acts on the item
    }

    // Let the screen reader say the list's own name first
    Timer::callAfterDelay (150, [safe = Component::SafePointer<SpeakingListBox> (this)]
    {
        if (safe != nullptr && safe->hasKeyboardFocus (true))
            safe->speakCurrentRow();
    });
}

bool SpeakingListBox::keyPressed (const KeyPress& key)
{
    const auto before = getSelectedRow();
    const auto used = ListBox::keyPressed (key);

    if (used && getSelectedRow() != before)
        speakCurrentRow();

    return used;
}

void SpeakingListBox::speakCurrentRow()
{
    auto* model = getListBoxModel();
    const auto numRows = model != nullptr ? model->getNumRows() : 0;

    if (numRows <= 0)
    {
        announce (emptyMessage.isNotEmpty() ? emptyMessage : TRANS ("List is empty"));
        return;
    }

    const auto row = getSelectedRow();

    if (! isPositiveAndBelow (row, numRows))
        return;

    announce (model->getNameForRow (row) + ", " + String (row + 1) + " " + TRANS ("of") + " " + String (numRows));
}

//==============================================================================
AudioDeviceSelectorHelper::AudioDeviceSelectorHelper (AudioDeviceSelectorComponent& sel, AudioDeviceManager& dm)
    : selector (&sel), manager (dm)
{
    manager.addChangeListener (this);
    Desktop::getInstance().addFocusChangeListener (this);
    sel.addComponentListener (this);
    refresh();
}

AudioDeviceSelectorHelper::~AudioDeviceSelectorHelper()
{
    manager.removeChangeListener (this);
    Desktop::getInstance().removeFocusChangeListener (this);

    if (selector != nullptr)
    {
        selector->removeComponentListener (this);

        forEachDescendant (*selector, [this] (Component* c)
        {
            if (c->getProperties().contains ("sonoA11yKeys"))
            {
                c->removeKeyListener (this);
                c->getProperties().remove ("sonoA11yKeys");
            }
        });
    }
}

void AudioDeviceSelectorHelper::refresh()
{
    if (selector == nullptr || refreshing)
        return;

    const ScopedValueSetter<bool> svs (refreshing, true);

    std::vector<ListBox*> channelLists;
    std::vector<Button*> selectAllButtons;

    forEachDescendant (*selector, [&] (Component* c)
    {
        if (auto* label = dynamic_cast<Label*> (c))
        {
            if (auto* owner = label->getAttachedComponent())
            {
                const auto name = nameFromLabelText (label->getText());

                if (name.isNotEmpty() && owner->getTitle() != name)
                    owner->setTitle (name);

                // The control now carries this text as its own name
                label->setAccessible (false);

                if (auto* list = dynamic_cast<ListBox*> (owner))
                    channelLists.push_back (list);
            }
        }
        else if (auto* button = dynamic_cast<Button*> (c))
        {
            if (button->getButtonText() == TRANS ("Select All"))
                selectAllButtons.push_back (button);

            // Make the tooltip (e.g. "Plays a test tone") available as the spoken description
            if (button->getDescription().isEmpty() && button->getTooltip().isNotEmpty())
                button->setDescription (button->getTooltip());
        }
    });

    // Space / Enter toggles a channel and speaks the result
    for (auto* list : channelLists)
    {
        if (! list->getProperties().contains ("sonoA11yKeys"))
        {
            list->addKeyListener (this);
            list->getProperties().set ("sonoA11yKeys", true);
        }
    }

    // Two buttons are both called "Select All"; say which channel list each one is for
    for (auto* button : selectAllButtons)
    {
        const auto bb = selector->getLocalArea (button->getParentComponent(), button->getBounds());
        ListBox* best = nullptr;
        int bestDistance = std::numeric_limits<int>::max();

        for (auto* list : channelLists)
        {
            const auto lb = selector->getLocalArea (list->getParentComponent(), list->getBounds());
            const auto distance = std::abs (lb.getCentreY() - bb.getCentreY());

            if (distance < bestDistance)
            {
                bestDistance = distance;
                best = list;
            }
        }

        if (best != nullptr && best->getTitle().isNotEmpty())
        {
            const auto name = button->getButtonText() + ": " + best->getTitle();

            if (button->getTitle() != name)
                button->setTitle (name);
        }
    }
}

void AudioDeviceSelectorHelper::changeListenerCallback (ChangeBroadcaster*)
{
    // The selector rebuilds its own controls in response to this same message,
    // so wait until it has finished before naming controls and restoring focus.
    MessageManager::callAsync ([weakThis = WeakReference<AudioDeviceSelectorHelper> (this)]
    {
        if (weakThis != nullptr)
            weakThis->afterDeviceChange();
    });
}

void AudioDeviceSelectorHelper::afterDeviceChange()
{
    refresh();
    restoreFocusIfLost();
}

void AudioDeviceSelectorHelper::restoreFocusIfLost()
{
    if (selector == nullptr || ! selector->isShowing())
        return;

    // Still alive and focused? Nothing to do.
    if (lastFocused != nullptr || lastFocusedName.isEmpty())
        return;

    auto* focused = Component::getCurrentlyFocusedComponent();

    const bool focusWasLost = focused == nullptr
                               || ! focused->isShowing()
                               || focused == selector.getComponent()
                               || focused->isParentOf (selector.getComponent());

    if (! focusWasLost)
        return;

    if (auto* replacement = findFocusableByName (*selector, lastFocusedName))
    {
        scrollIntoView (replacement);
        replacement->grabKeyboardFocus();
    }
}

namespace
{
    // Speaks a channel row like "Input 1 + 2, checked, 1 of 4".
    // The row names from JUCE end with ", selected" when the channel is on.
    void speakChannelRow (ListBox& list, int row, AccessibilityHandler::AnnouncementPriority priority)
    {
        auto* model = list.getListBoxModel();
        const auto numRows = model != nullptr ? model->getNumRows() : 0;

        if (numRows <= 0)
        {
            announce (list.getTitle() + ", " + TRANS ("no channels"), priority);
            return;
        }

        if (! isPositiveAndBelow (row, numRows))
            return;

        const auto suffix = ", " + TRANS ("selected");
        auto name = model->getNameForRow (row);
        const bool isOn = name.endsWith (suffix);

        if (isOn)
            name = name.dropLastCharacters (suffix.length());

        announce (name + ", " + (isOn ? TRANS ("checked") : TRANS ("not checked"))
                    + ", " + String (row + 1) + " " + TRANS ("of") + " " + String (numRows),
                  priority);
    }
}

void AudioDeviceSelectorHelper::globalFocusChanged (Component* focused)
{
    // Arriving on a channel list: pick a channel if none is picked, and say which one
    // and whether it's on (the list name itself is read by the screen reader).
    if (auto* list = dynamic_cast<ListBox*> (focused))
    {
        if (selector != nullptr && selector->isParentOf (list)
             && list->getProperties().contains ("sonoA11yKeys") && list != lastFocused.getComponent())
        {
            auto* model = list->getListBoxModel();

            if (model != nullptr && model->getNumRows() > 0 && list->getSelectedRow() < 0)
                list->selectRow (0);

            Timer::callAfterDelay (200, [safe = Component::SafePointer<ListBox> (list)]
            {
                if (safe != nullptr && safe->hasKeyboardFocus (true))
                    speakChannelRow (*safe, safe->getSelectedRow(), AccessibilityHandler::AnnouncementPriority::medium);
            });
        }
    }

    if (focused != nullptr && selector != nullptr && selector->isParentOf (focused))
    {
        lastFocused = focused;
        lastFocusedName = spokenNameOf (focused);

        // A row inside a list: remember the list itself
        if (lastFocusedName.isEmpty())
            if (auto* list = focused->findParentComponentOfClass<ListBox>())
            {
                lastFocused = list;
                lastFocusedName = spokenNameOf (list);
            }
    }
}

void AudioDeviceSelectorHelper::componentMovedOrResized (Component&, bool, bool wasResized)
{
    if (wasResized)
        refresh();
}

void AudioDeviceSelectorHelper::componentVisibilityChanged (Component&)
{
    refresh();
}

bool AudioDeviceSelectorHelper::keyPressed (const KeyPress& key, Component* origin)
{
    auto* list = dynamic_cast<ListBox*> (origin);

    if (list == nullptr || key.getModifiers().isAnyModifierKeyDown())
        return false;

    auto* model = list->getListBoxModel();

    if (model == nullptr || model->getNumRows() <= 0)
        return false;

    const bool isToggle = key.isKeyCode (KeyPress::spaceKey) || key.isKeyCode (KeyPress::returnKey);
    const bool isMove   = key.isKeyCode (KeyPress::upKey)     || key.isKeyCode (KeyPress::downKey)
                       || key.isKeyCode (KeyPress::homeKey)   || key.isKeyCode (KeyPress::endKey)
                       || key.isKeyCode (KeyPress::pageUpKey) || key.isKeyCode (KeyPress::pageDownKey);

    if (isMove)
    {
        // Let the list move its selection, then say where we are (JAWS is silent otherwise)
        const auto before = list->getSelectedRow();
        list->keyPressed (key);
        const auto after = list->getSelectedRow();

        if (after >= 0)
        {
            list->scrollToEnsureRowIsOnscreen (after);
            speakChannelRow (*list, after, after != before ? AccessibilityHandler::AnnouncementPriority::medium
                                                           : AccessibilityHandler::AnnouncementPriority::low);
        }

        return true;
    }

    if (! isToggle)
        return false;

    auto row = list->getSelectedRow();

    if (row < 0)
    {
        row = 0;
        list->selectRow (row);
    }

    model->returnKeyPressed (row); // turns the channel on or off
    list->repaintRow (row);

    speakChannelRow (*list, row, AccessibilityHandler::AnnouncementPriority::high);
    return true;
}

} // namespace SonoAccessibility

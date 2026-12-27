// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2020 Jesse Chappell


#pragma once

#include "SonoDrawableButton.h"

class SonoMultiStateDrawableButton : public SonoDrawableButton
{
public:
    SonoMultiStateDrawableButton(const String& buttonName, std::vector<std::unique_ptr<Drawable>> stateImages, std::vector<String> stateLabels);

    int getState() const { return currentState; }

    void setState(int state);

    // What the button sets ("Loop"); a screen reader gets it with the choice it is on ("Loop: Stop at End")
    void setSpokenName(const String & name);

protected:
    void internalClickCallback(const ModifierKeys &keys) override;
    
private:
    std::vector<std::unique_ptr<Drawable>> stateImages;
    std::vector<String> stateLabels;
    String spokenName;

    int currentState = 0;
    int numberOfStates;
};

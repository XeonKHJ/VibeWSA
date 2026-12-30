#pragma once

struct WindowHostApp;

/**
 * Externalized automated acceptance and stress suite driving WindowHostApp exclusively
 * through its public API (keeps the production WinUI 3 host thin and modular).
 */
void RunC2Acceptance(WindowHostApp& app);
void RunC3Acceptance(WindowHostApp& app);
void RunE1Stress(WindowHostApp& app);
void RunF1Acceptance(WindowHostApp& app);
void RunF4Acceptance(WindowHostApp& app);

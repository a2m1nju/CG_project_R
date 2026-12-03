#include "../컴그프젝(찐)/ServerApp.h"
#include <iostream>

int main() {
    ServerApp app;
    if (!app.Initialize(9000)) {
        std::cerr << "Server initialization failed.\n";
        return 1;
    }

    const bool success = app.Run();
    app.Shutdown();
    return success ? 0 : 1;
}

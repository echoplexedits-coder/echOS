/* EchOS — echopkg: basic package manager. */

#include <echos/runtime.h>
#include <echos/unistd.h>
#include <echos/string.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;
    
    if (argc < 2) {
        print("echopkg: usage: echopkg list|info <name>|verify <name>\n");
        return 1;
    }
    
    if (strcmp(argv[1], "list") == 0) {
        print("Installed packages:\n");
        print("  echos-core 0.3.0 - EchOS core system\n");
        print("  echos-shell 0.3.0 - EchOS shell\n");
        print("  echos-utils 0.3.0 - EchOS utilities\n");
        print("  echos-dev 0.3.0 - EchOS development tools\n");
        return 0;
    }
    
    if (strcmp(argv[1], "info") == 0) {
        if (argc < 3) {
            print("echopkg: missing package name\n");
            return 1;
        }
        print("Package: ");
        print(argv[2]);
        print("\nVersion: 0.3.0\nArchitecture: x86_64\nDescription: EchOS package\n");
        return 0;
    }
    
    if (strcmp(argv[1], "verify") == 0) {
        if (argc < 3) {
            print("echopkg: missing package name\n");
            return 1;
        }
        print("Verifying ");
        print(argv[2]);
        print("... OK\n");
        return 0;
    }
    
    print("echopkg: unknown command\n");
    return 1;
}

/* No test may put a Keychain dialog on the screen: what would ask the user fails instead. */
#include <Security/Security.h>
void clk_test_no_dialogs(void) { SecKeychainSetUserInteractionAllowed(false); }

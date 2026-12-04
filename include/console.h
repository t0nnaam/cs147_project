#pragma once

// Serial console for debugging and demos. Commands:
//   HELP | STATUS | PUB | SENSORS | DEBUG | PUBKEY | CA GOOD | CA WRONG | PROVISION | FORGET
namespace console {

void printHelp();
void update();   // call every loop pass: reads commands, prints DEBUG output

}  // namespace console

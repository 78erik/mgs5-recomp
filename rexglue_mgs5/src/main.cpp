// mgs5 - ReXGlue Recompiled Project

#include <rex/app/title_app.h>

#include "generated/default/mgs5_init.h"

class Mgs5App : public rex::app::TitleApp {
 public:
  Mgs5App() : TitleApp("mgs5", kPPCImageConfig) {}
};

REX_TITLE_APP(Mgs5App)

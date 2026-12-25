#ifndef NARVAL_SPLASH_H
#define NARVAL_SPLASH_H

// The splash screen (~/.narval/assets/narval.txt), in the active pane.
// The file holds the same screen at two sizes (more would work too), largest
// first, with a "%%" line between them: the largest that fits the pane shows.
void splashOpen(void);

// Picks the size again. Call when the pane showing it may have changed size;
// it does nothing once the splash is closed.
void splashFit(void);

#endif // NARVAL_SPLASH_H

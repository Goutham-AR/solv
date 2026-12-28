#ifndef SOLV_LSP_H
#define SOLV_LSP_H

/*
 * `solv lsp`: a language server, which an editor starts and talks to over stdin and
 * stdout. It checks the files that are open with the same scanner, parser, modules and
 * type checker as `solv check`, see lsp.c. With a path, it writes what it does there.
 * Returns the exit code.
 */
int lsp_main(const char* log_path);

#endif /* SOLV_LSP_H */

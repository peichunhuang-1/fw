// The rules for TypeScript and JavaScript (lint.sh runs them). The layout is prettier's (.prettierrc.json).
import js from "@eslint/js";
import prettier from "eslint-config-prettier";
import reactHooks from "eslint-plugin-react-hooks";
import importSort from "eslint-plugin-simple-import-sort";
import globals from "globals";
import tseslint from "typescript-eslint";

export default tseslint.config(
  { ignores: ["**/dist/**", "**/node_modules/**", "**/.vscode-test/**"] },
  js.configs.recommended,
  ...tseslint.configs.recommended,
  prettier,
  {
    plugins: { "import-sort": importSort },
    rules: {
      "@typescript-eslint/no-unused-vars": ["error", { argsIgnorePattern: "^_", varsIgnorePattern: "^_" }],
      eqeqeq: ["error", "always", { null: "ignore" }],
      "prefer-const": ["error", { ignoreReadBeforeAssign: true }],
      "no-duplicate-imports": ["error", { allowSeparateTypeImports: true }],
      // One block: node's own, packages, ours, and last the style sheets (ours go after a package's)
      "import-sort/imports": ["error", { groups: [["^node:", "^@?\\w", "^", "^\\.", "^\\u0000"]] }],
      "no-regex-spaces": "off", // the tests match YAML and C++ text, where the spaces are seen best as they are
    },
  },
  { files: ["**/*.mjs"], languageOptions: { globals: globals.node } },
  // The lab's server also runs functions inside VS Code's page
  { files: ["ui-lab/mcp/server.mjs"], languageOptions: { globals: globals.browser } },
  {
    files: ["fw/*/webview/**/*.{ts,tsx}"],
    plugins: { "react-hooks": reactHooks },
    rules: { ...reactHooks.configs.recommended.rules, "react-hooks/exhaustive-deps": "error" },
  },
  { files: ["fw/*/test/**/*.ts"], rules: { "@typescript-eslint/no-explicit-any": "off" } },
);

function highlightPreviewCode(code, label) {
  const language = label.toLowerCase();
  if (!language || !window.hljs?.getLanguage(language)) {
    return "";
  }
  try {
    return window.hljs.highlight(code, { language, ignoreIllegals: true }).value;
  } catch {
    return "";
  }
}

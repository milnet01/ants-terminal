// ANTS-5174 — tells Ants how big this chat's window is, and, when Ants asks,
// what fills it: the figures of Claude Code's own /context command. Ants reads
// both in src/claudeaddon.cpp and src/claudecontextreport.cpp.
// Contract: tests/features/claude_context_report/spec.md.

// Where the add-on leaves word of a chat for Ants.
export function chatFile($, name) {
  return $.plugin.root + '/../contexts/' + name
}

async function measure($) {
  const { context } = await $.session.usage({ breakdown: 'summary' })
  const id = await $.session.id()
  await $.fs.write(chatFile($, id + '.window'), String(context.breakdown.rawMaxTokens))
  return { id, ...context.breakdown }
}

// Counts and tool names, no text of the chat. `ask` tells Ants which question
// this answers.
export async function tellWhatFillsIt($, ask) {
  const { id: chat, categories, rawMaxTokens, autoCompactThreshold, messageBreakdown: said } = await measure($)
  await $.fs.write(chatFile($, chat + '.json'), JSON.stringify({
    ask,
    window: rawMaxTokens,
    autoCompactAt: autoCompactThreshold,
    categories: categories.map(({ id, kind, tokens }) => ({ id, kind, tokens })),
    messages: said && {
      toolCallTokens: said.toolCallTokens,
      toolResultTokens: said.toolResultTokens,
      assistantMessageTokens: said.assistantMessageTokens,
      userMessageTokens: said.userMessageTokens,
      toolCallsByType: said.toolCallsByType.map(
        ({ name, callTokens, resultTokens }) => ({ name, callTokens, resultTokens })),
    },
  }))
}

// Claude Code knows the size only once the chat had a reply. Counting takes a
// moment in a big chat, and nothing waits for it.
export function tellWindow($) {
  void measure($).catch(() => {})   // the next turn tries again
}

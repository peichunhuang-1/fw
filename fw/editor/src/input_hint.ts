// The grey text of an input box. Read as a value it misleads: an Enter on it gives an empty answer, not that text
// (ui-lab 05 F2; NN/g, "Placeholders in Form Fields Are Harmful"). So an example says it is one, what an empty answer
// means is said by the prompt, and a value meant to be taken is given as the box's value, selected, not as grey text.
export function exampleHint(hint: string): string {
  const h = hint.trim();
  if (h === "" || /^(e\.g\.|empty:)/i.test(h)) return hint;
  return `e.g. ${h}`;
}

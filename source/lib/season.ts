// Device-local calendar, inclusive from December 1 through January 31.
export function isSnowSeason(date: Date) {
  const month = date.getMonth();
  return month === 11 || month === 0;
}

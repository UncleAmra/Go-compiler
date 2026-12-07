package main

import "fmt"

func classify(n int) string {
	if n < 0 {
		return "negative"
	} else if n == 0 {
		return "zero"
	}
	return "positive"
}

func main() {
	fmt.Println(classify(-3), classify(0), classify(8))

	// Three-clause for loop
	sum := 0
	for i := 1; i <= 10; i++ {
		sum += i
	}
	fmt.Println("sum 1..10 =", sum)

	// Condition-only loop (Go's "while")
	n, steps := 27, 0
	for n != 1 {
		if n%2 == 0 {
			n /= 2
		} else {
			n = 3*n + 1
		}
		steps++
	}
	fmt.Println("collatz(27) steps:", steps)

	// Infinite loop with break and continue
	i := 0
	odd := 0
	for {
		i++
		if i > 20 {
			break
		}
		if i%2 == 0 {
			continue
		}
		odd += i
	}
	fmt.Println("sum of odd numbers up to 20:", odd)

	// if with an init statement
	if r := sum % 7; r != 0 {
		fmt.Println("55 mod 7 =", r)
	}
}

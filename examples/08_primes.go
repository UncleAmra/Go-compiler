package main

import "fmt"

const limit = 50

func isPrime(n int) bool {
	if n < 2 {
		return false
	}
	for d := 2; d*d <= n; d++ {
		if n%d == 0 {
			return false
		}
	}
	return true
}

func main() {
	count := 0
	for n := 2; n < limit; n++ {
		if isPrime(n) {
			fmt.Print(n, " ")
			count++
		}
	}
	fmt.Println()
	fmt.Println(count, "primes below", limit)
}
